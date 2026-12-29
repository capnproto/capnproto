// Copyright (c) 2013-2014 Sandstorm Development Group, Inc. and contributors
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

#include "serialize-packed.h"
#include <kj/debug.h>
#include "layout.h"
#include <algorithm>
#include <array>
#include <bit>

#if defined(__SSSE3__)
#include <tmmintrin.h>
#elif defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#elif defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace capnp {

namespace _ {  // private

namespace {

#if !defined(__POPCNT__) && !defined(__aarch64__) && !defined(_M_ARM64)
constexpr std::array<uint8_t, 256> makePopCountTable() {
  std::array<uint8_t, 256> table{};
  for (uint tag = 0; tag < 256; ++tag) {
    uint8_t count = 0;
    for (uint bit = 0; bit < 8; ++bit) {
      count += static_cast<uint8_t>((tag >> bit) & 1u);
    }
    table[tag] = count;
  }
  return table;
}

constexpr auto POPCNT_TABLE = makePopCountTable();
#endif

inline uint8_t popCountByte(uint8_t tag) {
#if defined(__POPCNT__) || defined(__aarch64__) || defined(_M_ARM64)
  return static_cast<uint8_t>(kj::popCount(tag));
#else
  return POPCNT_TABLE[tag];
#endif
}

constexpr std::array<std::array<uint8_t, 8>, 256> makePackIndexTable() {
  // For each tag byte, PACK_INDICES[tag][k] gives the source lane (0..7) of the k-th non-zero
  // byte in the unpacked word. Trailing entries beyond popCount(tag) are 0 and overwritten by the
  // next word (or ignored at stream end).
  std::array<std::array<uint8_t, 8>, 256> table{};
  for (uint tag = 0; tag < 256; ++tag) {
    uint8_t dst = 0;
    for (uint bit = 0; bit < 8; ++bit) {
      if ((tag & (1u << bit)) != 0u) {
        table[tag][dst++] = static_cast<uint8_t>(bit);
      }
    }
    while (dst < 8) {
      table[tag][dst++] = 0;
    }
  }
  return table;
}

constexpr auto PACK_INDICES = makePackIndexTable();

#if defined(__SSSE3__) || (defined(__aarch64__) && defined(__ARM_NEON))
constexpr std::array<std::array<uint8_t, 8>, 256> makeUnpackShuffleTable() {
  // Shuffle mask for pshufb (SSSE3) / vtbl1_u8 (AArch64 NEON): bit i set maps output byte i to
  // the running input offset; bit i clear emits 0x80, which both instructions zero out.
  std::array<std::array<uint8_t, 8>, 256> table{};
  for (uint tag = 0; tag < 256; ++tag) {
    uint8_t offset = 0;
    for (uint bit = 0; bit < 8; ++bit) {
      table[tag][bit] = ((tag & (1u << bit)) != 0u) ? offset++ : uint8_t(0x80);
    }
  }
  return table;
}

constexpr auto UNPACK_SHUFFLE = makeUnpackShuffleTable();
#else
constexpr std::array<std::array<uint8_t, 8>, 256> makeUnpackOffsetTable() {
  // For each tag byte, UNPACK_OFFSETS[tag][i] is the number of set bits strictly below bit i
  // (always in 0..7 for tag != 0xff, so in[offset] stays within the 8-byte lookahead window).
  std::array<std::array<uint8_t, 8>, 256> table{};
  for (uint tag = 0; tag < 256; ++tag) {
    uint8_t offset = 0;
    for (uint bit = 0; bit < 8; ++bit) {
      table[tag][bit] = offset;
      offset += static_cast<uint8_t>((tag >> bit) & 1u);
    }
  }
  return table;
}

constexpr std::array<uint64_t, 256> makeExpandMaskTable() {
  // Byte-lane mask with 0xff in byte i iff bit i of tag is set, matching host endianness.
  std::array<uint64_t, 256> table{};
  for (uint tag = 0; tag < 256; ++tag) {
    uint64_t mask = 0;
    for (uint bit = 0; bit < 8; ++bit) {
      if ((tag & (1u << bit)) != 0u) {
        uint shift = 0;
        if constexpr (std::endian::native == std::endian::little) {
          shift = bit * 8u;
        } else {
          shift = (7u - bit) * 8u;
        }
        mask |= uint64_t(0xffu) << shift;
      }
    }
    table[tag] = mask;
  }
  return table;
}

constexpr auto UNPACK_OFFSETS = makeUnpackOffsetTable();
constexpr auto EXPAND_MASK64 = makeExpandMaskTable();

inline void storeU64(uint8_t* ptr, uint64_t value) {
  auto buf = std::bit_cast<std::array<uint8_t, 8>>(value);
  std::copy_n(buf.data(), 8, ptr);
}
#endif

#if !defined(__SSE2__) && !defined(_M_X64) && !(defined(__aarch64__) && defined(__ARM_NEON))
inline uint64_t loadU64(const uint8_t* ptr) {
  std::array<uint8_t, 8> buf{};
  std::copy_n(ptr, 8, buf.data());
  return std::bit_cast<uint64_t>(buf);
}
#endif

// Unpack a single non-trivial word (0 < tag < 0xff). Caller guarantees at least 8 readable bytes
// at `in` and 8 writable bytes at `out`.
inline void unpackWord(uint8_t tag, const uint8_t* __restrict__ in, uint8_t* __restrict__ out) {
#if defined(__SSSE3__)
  __m128i v = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(in));
  __m128i shuf = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(UNPACK_SHUFFLE[tag].data()));
  _mm_storel_epi64(reinterpret_cast<__m128i*>(out), _mm_shuffle_epi8(v, shuf));
#elif defined(__aarch64__) && defined(__ARM_NEON)
  uint8x8_t v = vld1_u8(in);
  uint8x8_t shuf = vld1_u8(UNPACK_SHUFFLE[tag].data());
  vst1_u8(out, vtbl1_u8(v, shuf));
#else
  const auto& off = UNPACK_OFFSETS[tag];
  if constexpr (std::endian::native == std::endian::little) {
    uint32_t lo = (uint32_t(in[off[0]])      ) | (uint32_t(in[off[1]]) <<  8) |
                  (uint32_t(in[off[2]]) << 16) | (uint32_t(in[off[3]]) << 24);
    uint32_t hi = (uint32_t(in[off[4]])      ) | (uint32_t(in[off[5]]) <<  8) |
                  (uint32_t(in[off[6]]) << 16) | (uint32_t(in[off[7]]) << 24);
    uint64_t w = (uint64_t(lo) | (uint64_t(hi) << 32)) & EXPAND_MASK64[tag];
    storeU64(out, w);
  } else {
    uint32_t hi = (uint32_t(in[off[0]]) << 24) | (uint32_t(in[off[1]]) << 16) |
                  (uint32_t(in[off[2]]) <<  8) | (uint32_t(in[off[3]])      );
    uint32_t lo = (uint32_t(in[off[4]]) << 24) | (uint32_t(in[off[5]]) << 16) |
                  (uint32_t(in[off[6]]) <<  8) | (uint32_t(in[off[7]])      );
    uint64_t w = ((uint64_t(hi) << 32) | uint64_t(lo)) & EXPAND_MASK64[tag];
    storeU64(out, w);
  }
#endif
}

// Compute the 8-bit Cap'n Proto tag byte where bit i is 1 iff ptr[i] != 0.
inline uint8_t computeNonzeroTag(const uint8_t* ptr) {
#if defined(__SSE2__) || defined(_M_X64)
  __m128i v = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(ptr));
  uint32_t zeroMask = static_cast<uint32_t>(
      _mm_movemask_epi8(_mm_cmpeq_epi8(v, _mm_setzero_si128())));
  return static_cast<uint8_t>((~zeroMask) & 0xffu);
#elif defined(__aarch64__) && defined(__ARM_NEON)
  uint8x8_t v = vld1_u8(ptr);
  uint8x8_t nz = vtst_u8(v, v);
  static constexpr uint8_t BIT_WEIGHTS[8] = {1, 2, 4, 8, 16, 32, 64, 128};
  return vaddv_u8(vand_u8(nz, vld1_u8(BIT_WEIGHTS)));
#else
  // Bit 7 of each byte in `nz` is 1 iff the corresponding input byte is non-zero.
  // Adding 0x7f7f... to the low 7 bits sets bit 7 whenever bits 0..6 are non-zero without
  // carrying across byte boundaries; ORing `w` covers bytes with bit 7 set (e.g. 0x80).
  uint64_t w = loadU64(ptr);
  uint64_t nz = (((w & 0x7f7f7f7f7f7f7f7fULL) + 0x7f7f7f7f7f7f7f7fULL) | w)
              & 0x8080808080808080ULL;
  if constexpr (std::endian::native == std::endian::big) {
    nz = std::byteswap(nz);
  }
  // Pack bytes 0..3 into bit positions {0,8,16,24} and bytes 4..7 into {4,12,20,28}, then gather
  // all 8 bits into bits 24..31 with a carry-free, overflow-free multiply (product < 2^54).
  uint64_t folded = ((nz >> 7) | (nz >> 35)) & 0x11111111ULL;
  return static_cast<uint8_t>(((folded * 0x01020408ULL) >> 24) & 0xffu);
#endif
}

// Pack non-zero bytes of one 8-byte word (0 < tag < 0xff) into `out[0..popCount(tag))`.
// Caller guarantees at least 8 writable bytes at `out`.
inline void packWord(uint8_t tag, const uint8_t* __restrict__ in, uint8_t* __restrict__ out) {
#if defined(__SSSE3__)
  __m128i v = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(in));
  __m128i shuf = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(PACK_INDICES[tag].data()));
  _mm_storel_epi64(reinterpret_cast<__m128i*>(out), _mm_shuffle_epi8(v, shuf));
#elif defined(__aarch64__) && defined(__ARM_NEON)
  uint8x8_t v = vld1_u8(in);
  uint8x8_t shuf = vld1_u8(PACK_INDICES[tag].data());
  vst1_u8(out, vtbl1_u8(v, shuf));
#else
  const auto& idx = PACK_INDICES[tag];
  out[0] = in[idx[0]];
  out[1] = in[idx[1]];
  out[2] = in[idx[2]];
  out[3] = in[idx[3]];
  out[4] = in[idx[4]];
  out[5] = in[idx[5]];
  out[6] = in[idx[6]];
  out[7] = in[idx[7]];
#endif
}

// Return true iff at least two of the 8 bytes at `ptr` are zero.
inline bool hasAtLeastTwoZeroBytes(const uint8_t* ptr) {
#if defined(__SSE2__) || defined(_M_X64)
  __m128i v = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(ptr));
  uint32_t zeroMask = static_cast<uint32_t>(
      _mm_movemask_epi8(_mm_cmpeq_epi8(v, _mm_setzero_si128()))) & 0xffu;
  return zeroMask != 0u && !std::has_single_bit(zeroMask);
#elif defined(__aarch64__) && defined(__ARM_NEON)
  uint8x8_t v = vld1_u8(ptr);
  uint8x8_t isZero = vshr_n_u8(vceq_u8(v, vdup_n_u8(0)), 7);
  return vaddv_u8(isZero) >= 2;
#else
  uint64_t w = loadU64(ptr);
  uint64_t zeroBits = ~(((w & 0x7f7f7f7f7f7f7f7fULL) + 0x7f7f7f7f7f7f7f7fULL) | w)
                    & 0x8080808080808080ULL;
  return zeroBits != 0 && !std::has_single_bit(zeroBits);
#endif
}

}  // namespace

PackedInputStream::PackedInputStream(kj::BufferedInputStream& inner): inner(inner) {}
PackedInputStream::~PackedInputStream() noexcept(false) {}

size_t PackedInputStream::tryRead(kj::ArrayPtr<byte> dstArray, size_t minBytes) {
  auto maxBytes = dstArray.size();
  uint8_t* const dst = dstArray.begin();
  if (maxBytes == 0) {
    return 0;
  }

  KJ_DREQUIRE(minBytes % sizeof(word) == 0, "PackedInputStream reads must be word-aligned.");
  KJ_DREQUIRE(maxBytes % sizeof(word) == 0, "PackedInputStream reads must be word-aligned.");

  uint8_t* __restrict__ out = dst;
  uint8_t* const outEnd = dst + maxBytes;
  uint8_t* const outMin = dst + minBytes;

  kj::ArrayPtr<const byte> buffer = inner.tryGetReadBuffer();
  if (buffer.size() == 0) {
    return 0;
  }
  const uint8_t* inBufStart = reinterpret_cast<const uint8_t*>(buffer.begin());
  const uint8_t* __restrict__ in = inBufStart;
  const uint8_t* inBufEnd = reinterpret_cast<const uint8_t*>(buffer.end());

  auto refreshBuffer = [&]() {
    inner.skip(buffer.size());
    buffer = inner.getReadBuffer();
    KJ_REQUIRE(buffer.size() > 0, "Premature end of packed input.");
    inBufStart = reinterpret_cast<const uint8_t*>(buffer.begin());
    in = inBufStart;
    inBufEnd = reinterpret_cast<const uint8_t*>(buffer.end());
  };

  for (;;) {
    // Fast path: while at least 10 bytes remain in the input buffer, a single word (plus any
    // following run-length byte for tag 0x00 or 0xff) can be unpacked without per-byte bounds
    // checks, and buffer bounds stay cached in registers across words.
    while (static_cast<size_t>(inBufEnd - in) >= 10) {
      KJ_DASSERT((out - dst) % sizeof(word) == 0,
                 "Output pointer should always be aligned here.");

      uint8_t tag = *in++;
      if (tag == 0) {
        size_t runLength = (static_cast<size_t>(*in++) + 1u) * sizeof(word);
        KJ_REQUIRE(runLength <= static_cast<size_t>(outEnd - out),
                   "Packed input did not end cleanly on a segment boundary.");
        kj::arrayPtr(out, runLength).fill(0);
        out += runLength;
      } else if (tag == 0xffu) {
        std::copy_n(in, sizeof(word), out);
        out += sizeof(word);
        in += sizeof(word);

        size_t runLength = static_cast<size_t>(*in++) * sizeof(word);
        KJ_REQUIRE(runLength <= static_cast<size_t>(outEnd - out),
                   "Packed input did not end cleanly on a segment boundary.");

        size_t inRemaining = static_cast<size_t>(inBufEnd - in);
        if (inRemaining >= runLength) {
          // Fast path.
          std::copy_n(in, runLength, out);
          out += runLength;
          in += runLength;
        } else {
          // Copy over the first buffer, then do one big read for the rest.
          std::copy_n(in, inRemaining, out);
          out += inRemaining;
          runLength -= inRemaining;

          inner.skip(buffer.size());
          inner.read(kj::arrayPtr(out, runLength));
          out += runLength;

          if (out == outEnd) {
            return maxBytes;
          } else {
            buffer = inner.getReadBuffer();
            inBufStart = reinterpret_cast<const uint8_t*>(buffer.begin());
            in = inBufStart;
            inBufEnd = reinterpret_cast<const uint8_t*>(buffer.end());

            // Skip the bounds check below since we just did the same check above.
            continue;
          }
        }
      } else {
        unpackWord(tag, in, out);
        out += sizeof(word);
        in += popCountByte(tag);
      }

      if (out == outEnd) {
        inner.skip(static_cast<size_t>(in - inBufStart));
        return maxBytes;
      }
    }

    KJ_DASSERT((out - dst) % sizeof(word) == 0,
               "Output pointer should always be aligned here.");

    if (out >= outMin) {
      // We read at least the minimum amount, so go ahead and return.
      inner.skip(static_cast<size_t>(in - inBufStart));
      return static_cast<size_t>(out - dst);
    }

    if (in == inBufEnd) {
      refreshBuffer();
      continue;
    }

    // We have at least 1, but not 10, bytes available. We need to read slowly, doing a bounds
    // check on each byte.
    uint8_t tag = *in++;

    for (uint i = 0; i < 8; i++) {
      if ((tag & (1u << i)) != 0u) {
        if (in == inBufEnd) {
          refreshBuffer();
        }
        *out++ = *in++;
      } else {
        *out++ = 0;
      }
    }

    if (in == inBufEnd && (tag == 0 || tag == 0xffu)) {
      refreshBuffer();
    }

    if (tag == 0) {
      KJ_DASSERT(inBufEnd - in > 0, "Should always have non-empty buffer here.");

      size_t runLength = static_cast<size_t>(*in++) * sizeof(word);

      KJ_REQUIRE(runLength <= static_cast<size_t>(outEnd - out),
                 "Packed input did not end cleanly on a segment boundary.");
      kj::arrayPtr(out, runLength).fill(0);
      out += runLength;

    } else if (tag == 0xffu) {
      KJ_DASSERT(inBufEnd - in > 0, "Should always have non-empty buffer here.");

      size_t runLength = static_cast<size_t>(*in++) * sizeof(word);

      KJ_REQUIRE(runLength <= static_cast<size_t>(outEnd - out),
                 "Packed input did not end cleanly on a segment boundary.");

      size_t inRemaining = static_cast<size_t>(inBufEnd - in);
      if (inRemaining >= runLength) {
        // Fast path.
        std::copy_n(in, runLength, out);
        out += runLength;
        in += runLength;
      } else {
        // Copy over the first buffer, then do one big read for the rest.
        std::copy_n(in, inRemaining, out);
        out += inRemaining;
        runLength -= inRemaining;

        inner.skip(buffer.size());
        inner.read(kj::arrayPtr(out, runLength));
        out += runLength;

        if (out == outEnd) {
          return maxBytes;
        } else {
          buffer = inner.getReadBuffer();
          inBufStart = reinterpret_cast<const uint8_t*>(buffer.begin());
          in = inBufStart;
          inBufEnd = reinterpret_cast<const uint8_t*>(buffer.end());

          // Skip the bounds check below since we just did the same check above.
          continue;
        }
      }
    }

    if (out == outEnd) {
      inner.skip(static_cast<size_t>(in - inBufStart));
      return maxBytes;
    }
  }
}

void PackedInputStream::skip(size_t bytes) {
  // We can't just read into buffers because buffers must end on block boundaries.

  if (bytes == 0) {
    return;
  }

  KJ_DREQUIRE(bytes % sizeof(word) == 0, "PackedInputStream reads must be word-aligned.");

  kj::ArrayPtr<const byte> buffer = inner.getReadBuffer();
  const uint8_t* inBufStart = reinterpret_cast<const uint8_t*>(buffer.begin());
  const uint8_t* __restrict__ in = inBufStart;
  const uint8_t* inBufEnd = reinterpret_cast<const uint8_t*>(buffer.end());

  auto refreshBuffer = [&]() {
    inner.skip(buffer.size());
    buffer = inner.getReadBuffer();
    KJ_REQUIRE(buffer.size() > 0, "Premature end of packed input.");
    inBufStart = reinterpret_cast<const uint8_t*>(buffer.begin());
    in = inBufStart;
    inBufEnd = reinterpret_cast<const uint8_t*>(buffer.end());
  };

  for (;;) {
    while (static_cast<size_t>(inBufEnd - in) >= 10) {
      uint8_t tag = *in++;
      if (tag == 0) {
        size_t runLength = (static_cast<size_t>(*in++) + 1u) * sizeof(word);
        KJ_REQUIRE(runLength <= bytes,
                   "Packed input did not end cleanly on a segment boundary.");
        bytes -= runLength;
      } else if (tag == 0xffu) {
        in += sizeof(word);
        bytes -= sizeof(word);

        size_t runLength = static_cast<size_t>(*in++) * sizeof(word);
        KJ_REQUIRE(runLength <= bytes,
                   "Packed input did not end cleanly on a segment boundary.");
        bytes -= runLength;

        size_t inRemaining = static_cast<size_t>(inBufEnd - in);
        if (inRemaining > runLength) {
          // Fast path.
          in += runLength;
        } else {
          // Forward skip to the underlying stream.
          runLength -= inRemaining;
          inner.skip(buffer.size() + runLength);

          if (bytes == 0) {
            return;
          } else {
            buffer = inner.getReadBuffer();
            inBufStart = reinterpret_cast<const uint8_t*>(buffer.begin());
            in = inBufStart;
            inBufEnd = reinterpret_cast<const uint8_t*>(buffer.end());

            // Skip the bounds check below since we just did the same check above.
            continue;
          }
        }
      } else {
        in += popCountByte(tag);
        bytes -= sizeof(word);
      }

      if (bytes == 0) {
        inner.skip(static_cast<size_t>(in - inBufStart));
        return;
      }
    }

    if (in == inBufEnd) {
      refreshBuffer();
      continue;
    }

    // We have at least 1, but not 10, bytes available. We need to read slowly, doing a bounds
    // check on each byte.
    uint8_t tag = *in++;

    for (uint i = 0; i < 8; i++) {
      if ((tag & (1u << i)) != 0u) {
        if (in == inBufEnd) {
          refreshBuffer();
        }
        in++;
      }
    }
    bytes -= sizeof(word);

    if (in == inBufEnd && (tag == 0 || tag == 0xffu)) {
      refreshBuffer();
    }

    if (tag == 0) {
      KJ_DASSERT(inBufEnd - in > 0, "Should always have non-empty buffer here.");

      size_t runLength = static_cast<size_t>(*in++) * sizeof(word);

      KJ_REQUIRE(runLength <= bytes, "Packed input did not end cleanly on a segment boundary.");

      bytes -= runLength;

    } else if (tag == 0xffu) {
      KJ_DASSERT(inBufEnd - in > 0, "Should always have non-empty buffer here.");

      size_t runLength = static_cast<size_t>(*in++) * sizeof(word);

      KJ_REQUIRE(runLength <= bytes, "Packed input did not end cleanly on a segment boundary.");

      bytes -= runLength;

      size_t inRemaining = static_cast<size_t>(inBufEnd - in);
      if (inRemaining > runLength) {
        // Fast path.
        in += runLength;
      } else {
        // Forward skip to the underlying stream.
        runLength -= inRemaining;
        inner.skip(buffer.size() + runLength);

        if (bytes == 0) {
          return;
        } else {
          buffer = inner.getReadBuffer();
          inBufStart = reinterpret_cast<const uint8_t*>(buffer.begin());
          in = inBufStart;
          inBufEnd = reinterpret_cast<const uint8_t*>(buffer.end());

          // Skip the bounds check below since we just did the same check above.
          continue;
        }
      }
    }

    if (bytes == 0) {
      inner.skip(static_cast<size_t>(in - inBufStart));
      return;
    }
  }
}

// -------------------------------------------------------------------

PackedOutputStream::PackedOutputStream(kj::BufferedOutputStream& inner)
    : inner(inner) {}
PackedOutputStream::~PackedOutputStream() noexcept(false) {}

void PackedOutputStream::write(kj::ArrayPtr<const byte> src) {
  kj::ArrayPtr<byte> buffer = inner.getWriteBuffer();
  byte slowBuffer[20]{};

  uint8_t* outBufStart = reinterpret_cast<uint8_t*>(buffer.begin());
  uint8_t* __restrict__ out = outBufStart;
  uint8_t* outBufEnd = reinterpret_cast<uint8_t*>(buffer.end());

  const uint8_t* __restrict__ in = src.begin();
  const uint8_t* const inEnd = src.end();

  while (in < inEnd) {
    if (static_cast<size_t>(outBufEnd - out) < 10) {
      // Oops, we're out of space. We need at least 10 bytes for the fast path, since we don't
      // bounds-check on every byte.

      // Write what we have so far.
      inner.write(buffer.first(static_cast<size_t>(out - outBufStart)));

      // Use a slow buffer into which we'll encode 10 to 20 bytes. This should get us past the
      // output stream's buffer boundary.
      buffer = kj::arrayPtr(slowBuffer, sizeof(slowBuffer));
      outBufStart = reinterpret_cast<uint8_t*>(buffer.begin());
      out = outBufStart;
      outBufEnd = reinterpret_cast<uint8_t*>(buffer.end());
    }

    while (in < inEnd && static_cast<size_t>(outBufEnd - out) >= 10) {
      uint8_t tag = computeNonzeroTag(in);

      if (tag == 0) {
        // An all-zero word is followed by a count of consecutive zero words (not including the
        // first one).
        in += sizeof(word);
        *out++ = 0;

        // We can check a whole word at a time. (Here is where we use the assumption that `src` is
        // word-aligned.)
        const uint64_t* inWord = reinterpret_cast<const uint64_t*>(in);

        // The count must fit in 1 byte, so limit to 255 words.
        const uint64_t* limit = reinterpret_cast<const uint64_t*>(inEnd);
        if (limit - inWord > 255) {
          limit = inWord + 255;
        }

        while (inWord < limit && *inWord == 0) {
          ++inWord;
        }

        // Write the count.
        *out++ = static_cast<uint8_t>(inWord - reinterpret_cast<const uint64_t*>(in));

        // Advance input.
        in = reinterpret_cast<const uint8_t*>(inWord);

      } else if (tag == 0xffu) {
        // An all-nonzero word is followed by a count of consecutive uncompressed words, followed
        // by the uncompressed words themselves.
        *out++ = 0xffu;
        std::copy_n(in, sizeof(word), out);
        in += sizeof(word);
        out += sizeof(word);

        // Count the number of consecutive words in the input which have no more than a single
        // zero-byte. We look for at least two zeros because that's the point where our compression
        // scheme becomes a net win.
        // TODO(perf): Maybe look for three zeros? Compressing a two-zero word is a loss if the
        //   following word has no zeros.
        const uint8_t* runStart = in;

        const uint8_t* limit = inEnd;
        if (static_cast<size_t>(limit - in) > 255 * sizeof(word)) {
          limit = in + 255 * sizeof(word);
        }

        while (in < limit) {
          if (hasAtLeastTwoZeroBytes(in)) {
            break;
          }
          in += sizeof(word);
        }

        // Write the count.
        size_t count = static_cast<size_t>(in - runStart);
        *out++ = static_cast<uint8_t>(count / sizeof(word));

        if (count <= static_cast<size_t>(outBufEnd - out)) {
          // There's enough space to copy directly into the output buffer.
          std::copy_n(runStart, count, out);
          out += count;
        } else {
          // Input overruns the output buffer. We'll give it to the output stream in one chunk and
          // let it decide what to do.
          inner.write(buffer.first(static_cast<size_t>(out - outBufStart)));
          inner.write(kj::arrayPtr(runStart, count));
          buffer = inner.getWriteBuffer();
          outBufStart = reinterpret_cast<uint8_t*>(buffer.begin());
          out = outBufStart;
          outBufEnd = reinterpret_cast<uint8_t*>(buffer.end());
        }

      } else {
        *out++ = tag;
        packWord(tag, in, out);
        in += sizeof(word);
        out += popCountByte(tag);
      }
    }
  }

  // Write whatever is left.
  inner.write(buffer.first(static_cast<size_t>(out - outBufStart)));
}

}  // namespace _ (private)

// =======================================================================================

PackedMessageReader::PackedMessageReader(
    kj::BufferedInputStream& inputStream, ReaderOptions options, kj::ArrayPtr<word> scratchSpace)
    : PackedInputStream(inputStream),
      InputStreamMessageReader(static_cast<PackedInputStream&>(*this), options, scratchSpace) {}

PackedMessageReader::~PackedMessageReader() noexcept(false) {}

PackedFdMessageReader::PackedFdMessageReader(
    int fd, ReaderOptions options, kj::ArrayPtr<word> scratchSpace)
    : FdInputStream(fd),
      BufferedInputStreamWrapper(static_cast<FdInputStream&>(*this)),
      PackedMessageReader(static_cast<BufferedInputStreamWrapper&>(*this),
                          options, scratchSpace) {}

PackedFdMessageReader::PackedFdMessageReader(
    kj::OwnFd fd, ReaderOptions options, kj::ArrayPtr<word> scratchSpace)
    : FdInputStream(kj::mv(fd)),
      BufferedInputStreamWrapper(static_cast<FdInputStream&>(*this)),
      PackedMessageReader(static_cast<BufferedInputStreamWrapper&>(*this),
                          options, scratchSpace) {}

PackedFdMessageReader::~PackedFdMessageReader() noexcept(false) {}

void writePackedMessage(kj::BufferedOutputStream& output,
                        kj::ArrayPtr<const kj::ArrayPtr<const word>> segments) {
  _::PackedOutputStream packedOutput(output);
  writeMessage(packedOutput, segments);
}

void writePackedMessage(kj::OutputStream& output,
                        kj::ArrayPtr<const kj::ArrayPtr<const word>> segments) {
  KJ_IF_SOME(bufferedOutputPtr, kj::dynamicDowncastIfAvailable<kj::BufferedOutputStream>(output)) {
    writePackedMessage(bufferedOutputPtr, segments);
  } else {
    byte buffer[8192]{};
    kj::BufferedOutputStreamWrapper bufferedOutput(output, kj::arrayPtr(buffer, sizeof(buffer)));
    writePackedMessage(bufferedOutput, segments);
  }
}

void writePackedMessageToFd(int fd, kj::ArrayPtr<const kj::ArrayPtr<const word>> segments) {
  kj::FdOutputStream output(fd);
  writePackedMessage(output, segments);
}

size_t computeUnpackedSizeInWords(kj::ArrayPtr<const byte> packedBytes) {
  const byte* ptr = packedBytes.begin();
  const byte* end = packedBytes.end();

  size_t total = 0;
  while (ptr < end) {
    uint tag = *ptr;
    size_t count = kj::popCount(tag);
    total += 1;
    KJ_REQUIRE(end - ptr >= count, "invalid packed data");
    ptr += count + 1;

    if (tag == 0) {
      KJ_REQUIRE(ptr < end, "invalid packed data");
      total += *ptr++;
    } else if (tag == 0xff) {
      KJ_REQUIRE(ptr < end, "invalid packed data");
      size_t words = *ptr++;
      total += words;
      size_t bytes = words * sizeof(word);
      KJ_REQUIRE(end - ptr >= bytes, "invalid packed data");
      ptr += bytes;
    }
  }

  return total;
}

}  // namespace capnp
