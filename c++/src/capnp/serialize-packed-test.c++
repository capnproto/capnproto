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
#include <kj/compat/gtest.h>
#include <string>
#include <vector>
#include <stdlib.h>
#include "test-util.h"

namespace capnp {
namespace _ {  // private
namespace {

class TestPipe: public kj::BufferedInputStream, public kj::OutputStream {
public:
  TestPipe()
      : preferredReadSize(kj::maxValue), readPos(0) {}
  explicit TestPipe(size_t preferredReadSize)
      : preferredReadSize(preferredReadSize), readPos(0) {}
  ~TestPipe() {}

  const std::string& getData() { return data; }

  kj::ArrayPtr<const byte> getArray() {
    return kj::arrayPtr(reinterpret_cast<const byte*>(data.data()), data.size());
  }

  void resetRead(size_t preferredReadSize = kj::maxValue) {
    readPos = 0;
    this->preferredReadSize = preferredReadSize;
  }

  bool allRead() {
    return readPos == data.size();
  }

  void clear(size_t preferredReadSize = kj::maxValue) {
    resetRead(preferredReadSize);
    data.clear();
  }

  void write(kj::ArrayPtr<const byte> data) override {
    this->data.append(data.asChars().begin(), data.size());
  }

  size_t tryRead(kj::ArrayPtr<byte> buffer, size_t minBytes) override {
    size_t maxBytes = buffer.size();
    KJ_ASSERT(maxBytes <= data.size() - readPos, "Overran end of stream.");
    size_t amount = kj::min(maxBytes, kj::max(minBytes, preferredReadSize));
    memcpy(buffer.begin(), data.data() + readPos, amount);
    readPos += amount;
    return amount;
  }

  void skip(size_t bytes) override {
    KJ_ASSERT(bytes <= data.size() - readPos, "Overran end of stream.");
    readPos += bytes;
  }

  kj::ArrayPtr<const byte> tryGetReadBuffer() override {
    size_t amount = kj::min(data.size() - readPos, preferredReadSize);
    return kj::arrayPtr(reinterpret_cast<const byte*>(data.data() + readPos), amount);
  }

private:
  size_t preferredReadSize;
  std::string data;
  std::string::size_type readPos;
};

void expectPacksTo(kj::ArrayPtr<const byte> unpackedUnaligned, kj::ArrayPtr<const byte> packed) {
  TestPipe pipe;

  auto unpackedSizeInWords = computeUnpackedSizeInWords(packed);
  EXPECT_EQ(unpackedUnaligned.size(), unpackedSizeInWords * sizeof(word));

  // Make a guaranteed-to-be-aligned copy of the unpacked buffer.
  kj::Array<word> unpackedWords = kj::heapArray<word>(unpackedSizeInWords);
  if (unpackedUnaligned.size() != 0u) {
    memcpy(unpackedWords.begin(), unpackedUnaligned.begin(), unpackedUnaligned.size());
  }
  kj::ArrayPtr<const byte> unpacked = unpackedWords.asBytes();

  // -----------------------------------------------------------------
  // write

  {
    kj::BufferedOutputStreamWrapper bufferedOut(pipe);
    PackedOutputStream packedOut(bufferedOut);
    packedOut.write(unpacked);
  }

  if (pipe.getData() != std::string(packed.asChars().begin(), packed.asChars().size())) {
    KJ_FAIL_ASSERT("Tried to pack `unpacked`, expected `packed`, got `pipe.getData()`",
                   unpacked, packed, pipe.getData().c_str());
    return;
  }

  // -----------------------------------------------------------------
  // read

  kj::Array<byte> roundTrip = kj::heapArray<byte>(unpacked.size());

  {
    PackedInputStream packedIn(pipe);
    packedIn.InputStream::read(roundTrip);
    EXPECT_TRUE(pipe.allRead());
  }

  if (roundTrip != unpacked) {
    KJ_FAIL_ASSERT("Tried to unpack `packed`, expected `unpacked`, got `roundTrip`",
                   packed, unpacked, roundTrip);
    return;
  }

  for (uint blockSize = 1; blockSize < packed.size(); blockSize <<= 1) {
    pipe.resetRead(blockSize);

    {
      PackedInputStream packedIn(pipe);
      packedIn.InputStream::read(roundTrip);
      EXPECT_TRUE(pipe.allRead());
    }

    if (roundTrip != unpacked) {
      KJ_FAIL_ASSERT("Tried to unpack `packed`, expected `unpacked`, got `roundTrip`",
                     packed, blockSize, unpacked, roundTrip);
    }
  }

  // -----------------------------------------------------------------
  // skip

  pipe.resetRead();

  {
    PackedInputStream packedIn(pipe);
    packedIn.skip(unpacked.size());
    EXPECT_TRUE(pipe.allRead());
  }

  for (uint blockSize = 1; blockSize < packed.size(); blockSize <<= 1) {
    pipe.resetRead(blockSize);

    {
      PackedInputStream packedIn(pipe);
      packedIn.skip(unpacked.size());
      EXPECT_TRUE(pipe.allRead());
    }
  }

  pipe.clear();

  // -----------------------------------------------------------------
  // write / read multiple

  {
    kj::BufferedOutputStreamWrapper bufferedOut(pipe);
    PackedOutputStream packedOut(bufferedOut);
    for (uint i = 0; i < 5; i++) {
      packedOut.write(unpacked);
    }
  }

  for (uint i = 0; i < 5; i++) {
    PackedInputStream packedIn(pipe);
    packedIn.InputStream::read(roundTrip);

    if (roundTrip != unpacked) {
      KJ_FAIL_ASSERT("Tried to unpack `packed`, expected `unpacked`, got `roundTrip`",
                     packed, i, unpacked, roundTrip);
    }
  }

  EXPECT_TRUE(pipe.allRead());
}

#ifdef __CDT_PARSER__
// CDT doesn't seem to understand these initializer lists.
#define expectPacksTo(...)
#endif

TEST(Packed, SimplePacking) {
  expectPacksTo({}, {});
  expectPacksTo({0,0,0,0,0,0,0,0}, {0,0});
  expectPacksTo({0,0,12,0,0,34,0,0}, {0x24,12,34});
  expectPacksTo({1,3,2,4,5,7,6,8}, {0xff,1,3,2,4,5,7,6,8,0});
  expectPacksTo({0,0,0,0,0,0,0,0,1,3,2,4,5,7,6,8}, {0,0,0xff,1,3,2,4,5,7,6,8,0});
  expectPacksTo({0,0,12,0,0,34,0,0,1,3,2,4,5,7,6,8}, {0x24,12,34,0xff,1,3,2,4,5,7,6,8,0});
  expectPacksTo({1,3,2,4,5,7,6,8,8,6,7,4,5,2,3,1}, {0xff,1,3,2,4,5,7,6,8,1,8,6,7,4,5,2,3,1});

  expectPacksTo(
      {1,2,3,4,5,6,7,8, 1,2,3,4,5,6,7,8, 1,2,3,4,5,6,7,8, 1,2,3,4,5,6,7,8, 0,2,4,0,9,0,5,1},
      {0xff,1,2,3,4,5,6,7,8, 3, 1,2,3,4,5,6,7,8, 1,2,3,4,5,6,7,8, 1,2,3,4,5,6,7,8, 0xd6,2,4,9,5,1});
  expectPacksTo(
      {1,2,3,4,5,6,7,8, 1,2,3,4,5,6,7,8, 6,2,4,3,9,0,5,1, 1,2,3,4,5,6,7,8, 0,2,4,0,9,0,5,1},
      {0xff,1,2,3,4,5,6,7,8, 3, 1,2,3,4,5,6,7,8, 6,2,4,3,9,0,5,1, 1,2,3,4,5,6,7,8, 0xd6,2,4,9,5,1});

  expectPacksTo(
      {8,0,100,6,0,1,1,2, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0, 0,0,1,0,2,0,3,1},
      {0xed,8,100,6,1,1,2, 0,2, 0xd4,1,2,3,1});
}

// =======================================================================================

class TestMessageBuilder: public MallocMessageBuilder {
  // A MessageBuilder that tries to allocate an exact number of total segments, by allocating
  // minimum-size segments until it reaches the number, then allocating one large segment to
  // finish.

public:
  explicit TestMessageBuilder(uint desiredSegmentCount)
      : MallocMessageBuilder(0, AllocationStrategy::FIXED_SIZE),
        desiredSegmentCount(desiredSegmentCount) {}
  ~TestMessageBuilder() {
    EXPECT_EQ(0u, desiredSegmentCount);
  }

  kj::ArrayPtr<word> allocateSegment(uint minimumSize) override {
    if (desiredSegmentCount <= 1) {
      if (desiredSegmentCount < 1) {
        ADD_FAILURE() << "Allocated more segments than desired.";
      } else {
        --desiredSegmentCount;
      }
      return MallocMessageBuilder::allocateSegment(SUGGESTED_FIRST_SEGMENT_WORDS);
    } else {
      --desiredSegmentCount;
      return MallocMessageBuilder::allocateSegment(minimumSize);
    }
  }

private:
  uint desiredSegmentCount;
};

TEST(Packed, RoundTrip) {
  TestMessageBuilder builder(1);
  initTestMessage(builder.initRoot<TestAllTypes>());

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessage(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripScratchSpace) {
  TestMessageBuilder builder(1);
  initTestMessage(builder.initRoot<TestAllTypes>());

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  word scratch[1024];
  PackedMessageReader reader(pipe, ReaderOptions(), kj::ArrayPtr<word>(scratch, 1024));
  checkTestMessage(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripLazy) {
  TestMessageBuilder builder(1);
  initTestMessage(builder.initRoot<TestAllTypes>());

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessage(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripOddSegmentCount) {
  TestMessageBuilder builder(7);
  initTestMessage(builder.initRoot<TestAllTypes>());

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessage(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripOddSegmentCountLazy) {
  TestMessageBuilder builder(7);
  initTestMessage(builder.initRoot<TestAllTypes>());

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessage(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripEvenSegmentCount) {
  TestMessageBuilder builder(10);
  initTestMessage(builder.initRoot<TestAllTypes>());

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessage(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripEvenSegmentCountLazy) {
  TestMessageBuilder builder(10);
  initTestMessage(builder.initRoot<TestAllTypes>());

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessage(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripTwoMessages) {
  TestMessageBuilder builder(1);
  initTestMessage(builder.initRoot<TestAllTypes>());

  TestMessageBuilder builder2(1);
  builder2.initRoot<TestAllTypes>().setTextField("Second message.");

  TestPipe pipe;
  writePackedMessage(pipe, builder);
  writePackedMessage(pipe, builder2);

  EXPECT_EQ(computeSerializedSizeInWords(builder) + computeSerializedSizeInWords(builder2),
            computeUnpackedSizeInWords(pipe.getArray()));

  {
    PackedMessageReader reader(pipe);
    checkTestMessage(reader.getRoot<TestAllTypes>());
  }

  {
    PackedMessageReader reader(pipe);
    EXPECT_EQ("Second message.", reader.getRoot<TestAllTypes>().getTextField());
  }
}

// =======================================================================================

TEST(Packed, RoundTripAllZero) {
  TestMessageBuilder builder(1);
  builder.initRoot<TestAllTypes>();

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessageAllZero(reader.getRoot<TestAllTypes>());

  // Segment table packs to 2 bytes.
  // Root pointer packs to 3 bytes.
  // Content packs to 2 bytes (zero span).
  EXPECT_LE(pipe.getData().size(), 7u);
}

TEST(Packed, RoundTripAllZeroScratchSpace) {
  TestMessageBuilder builder(1);
  builder.initRoot<TestAllTypes>();

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  word scratch[1024];
  PackedMessageReader reader(pipe, ReaderOptions(), kj::ArrayPtr<word>(scratch, 1024));
  checkTestMessageAllZero(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripAllZeroLazy) {
  TestMessageBuilder builder(1);
  builder.initRoot<TestAllTypes>();

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessageAllZero(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripAllZeroOddSegmentCount) {
  TestMessageBuilder builder(3);
  builder.initRoot<TestAllTypes>().initStructField().initStructField();

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessageAllZero(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripAllZeroOddSegmentCountLazy) {
  TestMessageBuilder builder(3);
  builder.initRoot<TestAllTypes>().initStructField().initStructField();

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessageAllZero(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripAllZeroEvenSegmentCount) {
  TestMessageBuilder builder(2);
  builder.initRoot<TestAllTypes>().initStructField().initStructField();

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessageAllZero(reader.getRoot<TestAllTypes>());
}

TEST(Packed, RoundTripAllZeroEvenSegmentCountLazy) {
  TestMessageBuilder builder(2);
  builder.initRoot<TestAllTypes>().initStructField().initStructField();

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  checkTestMessageAllZero(reader.getRoot<TestAllTypes>());
}

// =======================================================================================

TEST(Packed, RoundTripHugeString) {
  kj::String huge = kj::heapString(5023);
  huge.asArray().fill('x');

  TestMessageBuilder builder(1);
  builder.initRoot<TestAllTypes>().setTextField(huge);

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  EXPECT_TRUE(reader.getRoot<TestAllTypes>().getTextField() == huge);
}

TEST(Packed, RoundTripHugeStringScratchSpace) {
  kj::String huge = kj::heapString(5023);
  huge.asArray().fill('x');

  TestMessageBuilder builder(1);
  builder.initRoot<TestAllTypes>().setTextField(huge);

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  word scratch[1024];
  PackedMessageReader reader(pipe, ReaderOptions(), kj::ArrayPtr<word>(scratch, 1024));
  EXPECT_TRUE(reader.getRoot<TestAllTypes>().getTextField() == huge);
}

TEST(Packed, RoundTripHugeStringLazy) {
  kj::String huge = kj::heapString(5023);
  huge.asArray().fill('x');

  TestMessageBuilder builder(1);
  builder.initRoot<TestAllTypes>().setTextField(huge);

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  EXPECT_TRUE(reader.getRoot<TestAllTypes>().getTextField() == huge);
}

TEST(Packed, RoundTripHugeStringOddSegmentCount) {
  kj::String huge = kj::heapString(5023);
  huge.asArray().fill('x');

  TestMessageBuilder builder(3);
  builder.initRoot<TestAllTypes>().setTextField(huge);

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  EXPECT_TRUE(reader.getRoot<TestAllTypes>().getTextField() == huge);
}

TEST(Packed, RoundTripHugeStringOddSegmentCountLazy) {
  kj::String huge = kj::heapString(5023);
  huge.asArray().fill('x');

  TestMessageBuilder builder(3);
  builder.initRoot<TestAllTypes>().setTextField(huge);

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  EXPECT_TRUE(reader.getRoot<TestAllTypes>().getTextField() == huge);
}

TEST(Packed, RoundTripHugeStringEvenSegmentCount) {
  kj::String huge = kj::heapString(5023);
  huge.asArray().fill('x');

  TestMessageBuilder builder(2);
  builder.initRoot<TestAllTypes>().setTextField(huge);

  TestPipe pipe;
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  EXPECT_TRUE(reader.getRoot<TestAllTypes>().getTextField() == huge);
}

TEST(Packed, RoundTripHugeStringEvenSegmentCountLazy) {
  kj::String huge = kj::heapString(5023);
  huge.asArray().fill('x');

  TestMessageBuilder builder(2);
  builder.initRoot<TestAllTypes>().setTextField(huge);

  TestPipe pipe(1);
  writePackedMessage(pipe, builder);

  EXPECT_EQ(computeSerializedSizeInWords(builder), computeUnpackedSizeInWords(pipe.getArray()));

  PackedMessageReader reader(pipe);
  EXPECT_TRUE(reader.getRoot<TestAllTypes>().getTextField() == huge);
}

// TODO(test):  Test error cases.

TEST(Packed, AllTagPatterns) {
  // Build one stream containing all 256 tag patterns with distinct non-zero byte values
  // (including 0x01, 0x7f, 0x80, 0xfe, 0xff to exercise SWAR high-bit and sign edges).
  std::vector<byte> unpacked;
  std::vector<byte> expectedPacked;

  for (uint tag = 0; tag < 256; ++tag) {
    uint8_t wordBytes[8]{};
    expectedPacked.push_back(static_cast<byte>(tag));
    for (uint bit = 0; bit < 8; ++bit) {
      if ((tag & (1u << bit)) != 0u) {
        // Cycle through edge byte values: 0x01, 0x7f, 0x80, 0xfe, 0xff, plus unique mixes.
        uint8_t val = static_cast<uint8_t>(((tag * 37u + bit * 53u) & 0xffu));
        if (bit == 0) {
          val = (tag & 1u) ? uint8_t(0x80) : uint8_t(0x01);
        } else if (bit == 7) {
          val = uint8_t(0xff);
        } else if (val == 0) {
          val = uint8_t(0x7f);
        }
        wordBytes[bit] = val;
        expectedPacked.push_back(val);
      }
    }
    for (uint bit = 0; bit < 8; ++bit) {
      unpacked.push_back(wordBytes[bit]);
    }
    if (tag == 0 || tag == 0xffu) {
      // Tag 0x00 is immediately followed by tag 0x01 (non-zero), so zero run length is 0.
      // Tag 0xff is at the end of the stream, so literal run length is 0.
      expectedPacked.push_back(0);
    }
  }

  expectPacksTo(kj::arrayPtr(unpacked.data(), unpacked.size()),
                kj::arrayPtr(expectedPacked.data(), expectedPacked.size()));

  // Also test non-power-of-two chunk sizes around the 10-byte fast/slow threshold.
  TestPipe pipe;
  {
    kj::BufferedOutputStreamWrapper bufferedOut(pipe);
    PackedOutputStream packedOut(bufferedOut);
    kj::Array<word> aligned = kj::heapArray<word>(unpacked.size() / sizeof(word));
    memcpy(aligned.begin(), unpacked.data(), unpacked.size());
    packedOut.write(aligned.asBytes());
  }

  kj::Array<byte> roundTrip = kj::heapArray<byte>(unpacked.size());
  for (size_t chunk : {size_t(3), size_t(7), size_t(9), size_t(10), size_t(11), size_t(17)}) {
    pipe.resetRead(chunk);
    {
      PackedInputStream packedIn(pipe);
      packedIn.InputStream::read(roundTrip);
      EXPECT_TRUE(pipe.allRead());
    }
    EXPECT_TRUE(memcmp(roundTrip.begin(), unpacked.data(), unpacked.size()) == 0);

    pipe.resetRead(chunk);
    {
      PackedInputStream packedIn(pipe);
      packedIn.skip(unpacked.size());
      EXPECT_TRUE(pipe.allRead());
    }
  }
}

TEST(Packed, ZeroAndLiteralRunBoundaries) {
  // Zero runs spanning 1, 255, 256, 257, and 513 total words (count byte wraps at 255 extra words).
  for (size_t zeroWords : {size_t(1), size_t(2), size_t(255), size_t(256), size_t(257),
                           size_t(513)}) {
    std::vector<byte> unpacked(zeroWords * sizeof(word), byte(0));
    std::vector<byte> expectedPacked;
    size_t remaining = zeroWords;
    while (remaining > 0) {
      size_t run = kj::min(remaining - 1, size_t(255));
      expectedPacked.push_back(0);
      expectedPacked.push_back(static_cast<byte>(run));
      remaining -= 1 + run;
    }
    expectPacksTo(kj::arrayPtr(unpacked.data(), unpacked.size()),
                  kj::arrayPtr(expectedPacked.data(), expectedPacked.size()));
  }

  // Literal (0xff) runs spanning 1, 255, 256, 257, and 513 total words.
  for (size_t litWords : {size_t(1), size_t(2), size_t(255), size_t(256), size_t(257),
                          size_t(513)}) {
    std::vector<byte> unpacked(litWords * sizeof(word));
    for (size_t i = 0; i < unpacked.size(); ++i) {
      unpacked[i] = static_cast<byte>((i % 251u) + 1u);
    }
    std::vector<byte> expectedPacked;
    size_t pos = 0;
    while (pos < litWords) {
      expectedPacked.push_back(0xffu);
      for (size_t b = 0; b < 8; ++b) {
        expectedPacked.push_back(unpacked[pos * 8 + b]);
      }
      ++pos;
      size_t run = kj::min(litWords - pos, size_t(255));
      expectedPacked.push_back(static_cast<byte>(run));
      for (size_t w = 0; w < run; ++w) {
        for (size_t b = 0; b < 8; ++b) {
          expectedPacked.push_back(unpacked[(pos + w) * 8 + b]);
        }
      }
      pos += run;
    }
    expectPacksTo(kj::arrayPtr(unpacked.data(), unpacked.size()),
                  kj::arrayPtr(expectedPacked.data(), expectedPacked.size()));
  }

  // Inside a 0xff literal run, every single-zero-byte position (0..7) MUST continue the run,
  // while every pair of two zero bytes (i, j) MUST break the run.
  for (uint z0 = 0; z0 < 8; ++z0) {
    std::vector<byte> unpacked{
        1, 2, 3, 4, 5, 6, 7, 8,
        0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    };
    unpacked[8 + z0] = 0;
    std::vector<byte> expectedPacked{0xffu, 1, 2, 3, 4, 5, 6, 7, 8, 1};
    for (uint b = 0; b < 8; ++b) {
      expectedPacked.push_back(unpacked[8 + b]);
    }
    expectPacksTo(kj::arrayPtr(unpacked.data(), unpacked.size()),
                  kj::arrayPtr(expectedPacked.data(), expectedPacked.size()));
  }

  for (uint z0 = 0; z0 < 8; ++z0) {
    for (uint z1 = z0 + 1; z1 < 8; ++z1) {
      std::vector<byte> unpacked{
          1, 2, 3, 4, 5, 6, 7, 8,
          0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
      };
      unpacked[8 + z0] = 0;
      unpacked[8 + z1] = 0;
      uint8_t tag2 = static_cast<uint8_t>(0xffu ^ (1u << z0) ^ (1u << z1));
      std::vector<byte> expectedPacked{0xffu, 1, 2, 3, 4, 5, 6, 7, 8, 0, tag2};
      for (uint b = 0; b < 8; ++b) {
        if (b != z0 && b != z1) {
          expectedPacked.push_back(unpacked[8 + b]);
        }
      }
      expectPacksTo(kj::arrayPtr(unpacked.data(), unpacked.size()),
                    kj::arrayPtr(expectedPacked.data(), expectedPacked.size()));
    }
  }
}

TEST(Packed, SmallOutputBufferBoundaries) {
  // Stress PackedOutputStream::write when inner.getWriteBuffer() returns small buffers across the
  // 10-byte slowBuffer threshold and literal-run overruns.
  class SmallBufferedOutputStream final: public kj::BufferedOutputStream {
  public:
    explicit SmallBufferedOutputStream(size_t bufSize): buf(kj::heapArray<byte>(bufSize)) {}

    kj::ArrayPtr<byte> getWriteBuffer() override {
      return buf;
    }

    void write(kj::ArrayPtr<const byte> data) override {
      output.insert(output.end(), data.begin(), data.end());
    }

    std::vector<byte> output;
  private:
    kj::Array<byte> buf;
  };

  // Mix of zero runs, all 256 tags, and a multi-word literal run.
  std::vector<word> words(400);
  uint8_t* raw = reinterpret_cast<uint8_t*>(words.data());
  kj::arrayPtr(raw, words.size() * sizeof(word)).fill(0);
  for (uint tag = 0; tag < 256; ++tag) {
    for (uint bit = 0; bit < 8; ++bit) {
      if ((tag & (1u << bit)) != 0u) {
        raw[(16 + tag) * 8 + bit] = static_cast<uint8_t>(bit + 1u);
      }
    }
  }
  // 64 dense non-zero words at the end to force literal-run buffer overrun.
  for (size_t i = 300 * 8; i < 364 * 8; ++i) {
    raw[i] = static_cast<uint8_t>((i % 250u) + 1u);
  }
  kj::ArrayPtr<const byte> unpacked(raw, words.size() * sizeof(word));

  TestPipe refPipe;
  {
    kj::BufferedOutputStreamWrapper bufferedOut(refPipe);
    PackedOutputStream packedOut(bufferedOut);
    packedOut.write(unpacked);
  }

  for (size_t bufSize : {size_t(1), size_t(2), size_t(8), size_t(9), size_t(10), size_t(11),
                         size_t(16), size_t(19), size_t(20), size_t(21), size_t(32)}) {
    SmallBufferedOutputStream smallOut(bufSize);
    {
      PackedOutputStream packedOut(smallOut);
      packedOut.write(unpacked);
    }
    EXPECT_EQ(refPipe.getData().size(), smallOut.output.size());
    EXPECT_TRUE(memcmp(refPipe.getData().data(), smallOut.output.data(),
                       smallOut.output.size()) == 0);
  }
}

TEST(Packed, PartialTryReadAndSkip) {
  // Verify tryRead with minBytes < maxBytes stops cleanly at word boundaries and aligns with skip.
  std::vector<word> words(64);
  uint8_t* raw = reinterpret_cast<uint8_t*>(words.data());
  for (size_t w = 0; w < words.size(); ++w) {
    for (size_t b = 0; b < 8; ++b) {
      raw[w * 8 + b] = ((w + b) % 3 == 0) ? static_cast<uint8_t>(w + b + 1) : 0;
    }
  }
  kj::ArrayPtr<const byte> unpacked(raw, words.size() * sizeof(word));

  TestPipe pipe(13);
  {
    kj::BufferedOutputStreamWrapper bufferedOut(pipe);
    PackedOutputStream packedOut(bufferedOut);
    packedOut.write(unpacked);
  }

  std::vector<byte> result(unpacked.size(), byte(0));
  size_t totalRead = 0;
  {
    PackedInputStream packedIn(pipe);
    while (totalRead < unpacked.size()) {
      size_t got = packedIn.tryRead(
          kj::arrayPtr(result.data() + totalRead, unpacked.size() - totalRead), sizeof(word));
      EXPECT_GE(got, sizeof(word));
      EXPECT_EQ(got % sizeof(word), 0u);
      totalRead += got;
    }
    EXPECT_TRUE(pipe.allRead());
  }
  EXPECT_TRUE(memcmp(result.data(), unpacked.begin(), unpacked.size()) == 0);
}

}  // namespace
}  // namespace _ (private)
}  // namespace capnp
