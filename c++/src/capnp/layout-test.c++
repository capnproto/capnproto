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

#define CAPNP_PRIVATE
#include "layout.h"
#include "message.h"
#include "arena.h"
#include <kj/compat/gtest.h>

#if CAPNP_DEBUG_TYPES
namespace kj {
  template <typename T, typename U>
  String KJ_STRINGIFY(kj::Quantity<T, U> value) {
    return kj::str(unboundAs<uint64_t>(value / kj::unit<kj::Quantity<T, U>>()));
  }

  // Hack: Allow direct comparisons and multiplications so that we don't have to rewrite the code
  //   below.
  template <uint64_t maxN, typename T>
  inline constexpr Bounded<65535, T> operator*(uint a, Bounded<maxN, T> b) {
    return assumeBits<16>(a * unbound(b));
  }
  template <uint b>
  inline constexpr Bounded<65535, uint> operator*(uint a, BoundedConst<b>) {
    return assumeBits<16>(a * b);
  }
}
#endif

namespace capnp {
namespace _ {  // private
namespace {

TEST(WireFormat, SimpleRawDataStruct) {
  AlignedData<2> data = {{
    // Struct ref, offset = 1, dataSize = 1, pointerCount = 0
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    // Content for the data section.
    0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef
  }};

  StructReader reader = PointerReader::getRootUnchecked(data.words).getStruct(nullptr);

  EXPECT_EQ(0xefcdab8967452301ull, reader.getDataField<uint64_t>(0 * ELEMENTS));
  EXPECT_EQ(0u, reader.getDataField<uint64_t>(1 * ELEMENTS));
  EXPECT_EQ(0x67452301u, reader.getDataField<uint32_t>(0 * ELEMENTS));
  EXPECT_EQ(0xefcdab89u, reader.getDataField<uint32_t>(1 * ELEMENTS));
  EXPECT_EQ(0u, reader.getDataField<uint32_t>(2 * ELEMENTS));
  EXPECT_EQ(0x2301u, reader.getDataField<uint16_t>(0 * ELEMENTS));
  EXPECT_EQ(0x6745u, reader.getDataField<uint16_t>(1 * ELEMENTS));
  EXPECT_EQ(0xab89u, reader.getDataField<uint16_t>(2 * ELEMENTS));
  EXPECT_EQ(0xefcdu, reader.getDataField<uint16_t>(3 * ELEMENTS));
  EXPECT_EQ(0u, reader.getDataField<uint16_t>(4 * ELEMENTS));

  EXPECT_EQ(321u ^ 0xefcdab8967452301ull, reader.getDataField<uint64_t>(0 * ELEMENTS, 321u));
  EXPECT_EQ(321u ^ 0x67452301u, reader.getDataField<uint32_t>(0 * ELEMENTS, 321u));
  EXPECT_EQ(321u ^ 0x2301u, reader.getDataField<uint16_t>(0 * ELEMENTS, 321u));
  EXPECT_EQ(321u, reader.getDataField<uint64_t>(1 * ELEMENTS, 321u));
  EXPECT_EQ(321u, reader.getDataField<uint32_t>(2 * ELEMENTS, 321u));
  EXPECT_EQ(321u, reader.getDataField<uint16_t>(4 * ELEMENTS, 321u));

  // Bits
  EXPECT_TRUE (reader.getDataField<bool>(0 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(1 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(2 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(3 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(4 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(5 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(6 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(7 * ELEMENTS));

  EXPECT_TRUE (reader.getDataField<bool>( 8 * ELEMENTS));
  EXPECT_TRUE (reader.getDataField<bool>( 9 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(10 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(11 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(12 * ELEMENTS));
  EXPECT_TRUE (reader.getDataField<bool>(13 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(14 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(15 * ELEMENTS));

  EXPECT_TRUE (reader.getDataField<bool>(63 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(64 * ELEMENTS));

  EXPECT_TRUE (reader.getDataField<bool>(0 * ELEMENTS, false));
  EXPECT_FALSE(reader.getDataField<bool>(1 * ELEMENTS, false));
  EXPECT_TRUE (reader.getDataField<bool>(63 * ELEMENTS, false));
  EXPECT_FALSE(reader.getDataField<bool>(64 * ELEMENTS, false));
  EXPECT_FALSE(reader.getDataField<bool>(0 * ELEMENTS, true));
  EXPECT_TRUE (reader.getDataField<bool>(1 * ELEMENTS, true));
  EXPECT_FALSE(reader.getDataField<bool>(63 * ELEMENTS, true));
  EXPECT_TRUE (reader.getDataField<bool>(64 * ELEMENTS, true));
}

static const AlignedData<2> SUBSTRUCT_DEFAULT = {{0,0,0,0,1,0,0,0,  0,0,0,0,0,0,0,0}};
static const AlignedData<2> STRUCTLIST_ELEMENT_SUBSTRUCT_DEFAULT =
    {{0,0,0,0,1,0,0,0,  0,0,0,0,0,0,0,0}};

static constexpr StructSize STRUCTLIST_ELEMENT_SIZE(1 * WORDS, 1 * POINTERS);

static void setupStruct(StructBuilder builder) {
  builder.setDataField<uint64_t>(0 * ELEMENTS, 0x1011121314151617ull);
  builder.setDataField<uint32_t>(2 * ELEMENTS, 0x20212223u);
  builder.setDataField<uint16_t>(6 * ELEMENTS, 0x3031u);
  builder.setDataField<uint8_t>(14 * ELEMENTS, 0x40u);
  builder.setDataField<bool>(120 * ELEMENTS, false);
  builder.setDataField<bool>(121 * ELEMENTS, false);
  builder.setDataField<bool>(122 * ELEMENTS, true);
  builder.setDataField<bool>(123 * ELEMENTS, false);
  builder.setDataField<bool>(124 * ELEMENTS, true);
  builder.setDataField<bool>(125 * ELEMENTS, true);
  builder.setDataField<bool>(126 * ELEMENTS, true);
  builder.setDataField<bool>(127 * ELEMENTS, false);

  {
    StructBuilder subStruct = builder.getPointerField(0 * POINTERS).initStruct(
        StructSize(1 * WORDS, 0 * POINTERS));
    subStruct.setDataField<uint32_t>(0 * ELEMENTS, 123);
  }

  {
    ListBuilder list = builder.getPointerField(1 * POINTERS)
        .initList(ElementSize::FOUR_BYTES, 3 * ELEMENTS);
    EXPECT_EQ(3 * ELEMENTS, list.size());
    list.setDataElement<int32_t>(0 * ELEMENTS, 200);
    list.setDataElement<int32_t>(1 * ELEMENTS, 201);
    list.setDataElement<int32_t>(2 * ELEMENTS, 202);
  }

  {
    ListBuilder list = builder.getPointerField(2 * POINTERS).initStructList(
        4 * ELEMENTS, STRUCTLIST_ELEMENT_SIZE);
    EXPECT_EQ(4 * ELEMENTS, list.size());
    for (int i = 0; i < 4; i++) {
      StructBuilder element = list.getStructElement(i * ELEMENTS);
      element.setDataField<int32_t>(0 * ELEMENTS, 300 + i);
      element.getPointerField(0 * POINTERS)
             .initStruct(StructSize(1 * WORDS, 0 * POINTERS))
             .setDataField<int32_t>(0 * ELEMENTS, 400 + i);
    }
  }

  {
    ListBuilder list = builder.getPointerField(3 * POINTERS)
                              .initList(ElementSize::POINTER, 5 * ELEMENTS);
    EXPECT_EQ(5 * ELEMENTS, list.size());
    for (uint i = 0; i < 5; i++) {
      ListBuilder element = list.getPointerElement(i * ELEMENTS)
                                .initList(ElementSize::TWO_BYTES, (i + 1) * ELEMENTS);
      EXPECT_EQ((i + 1) * ELEMENTS, element.size());
      for (uint j = 0; j <= i; j++) {
        element.setDataElement<uint16_t>(j * ELEMENTS, 500 + j);
      }
    }
  }
}

static void checkStruct(StructBuilder builder) {
  EXPECT_EQ(0x1011121314151617ull, builder.getDataField<uint64_t>(0 * ELEMENTS));
  EXPECT_EQ(0x20212223u, builder.getDataField<uint32_t>(2 * ELEMENTS));
  EXPECT_EQ(0x3031u, builder.getDataField<uint16_t>(6 * ELEMENTS));
  EXPECT_EQ(0x40u, builder.getDataField<uint8_t>(14 * ELEMENTS));
  EXPECT_FALSE(builder.getDataField<bool>(120 * ELEMENTS));
  EXPECT_FALSE(builder.getDataField<bool>(121 * ELEMENTS));
  EXPECT_TRUE (builder.getDataField<bool>(122 * ELEMENTS));
  EXPECT_FALSE(builder.getDataField<bool>(123 * ELEMENTS));
  EXPECT_TRUE (builder.getDataField<bool>(124 * ELEMENTS));
  EXPECT_TRUE (builder.getDataField<bool>(125 * ELEMENTS));
  EXPECT_TRUE (builder.getDataField<bool>(126 * ELEMENTS));
  EXPECT_FALSE(builder.getDataField<bool>(127 * ELEMENTS));

  {
    StructBuilder subStruct = builder.getPointerField(0 * POINTERS).getStruct(
        StructSize(1 * WORDS, 0 * POINTERS), SUBSTRUCT_DEFAULT.words);
    EXPECT_EQ(123u, subStruct.getDataField<uint32_t>(0 * ELEMENTS));
  }

  {
    ListBuilder list = builder.getPointerField(1 * POINTERS)
                              .getList(ElementSize::FOUR_BYTES, nullptr);
    ASSERT_EQ(3 * ELEMENTS, list.size());
    EXPECT_EQ(200, list.getDataElement<int32_t>(0 * ELEMENTS));
    EXPECT_EQ(201, list.getDataElement<int32_t>(1 * ELEMENTS));
    EXPECT_EQ(202, list.getDataElement<int32_t>(2 * ELEMENTS));
  }

  {
    ListBuilder list = builder.getPointerField(2 * POINTERS)
                              .getStructList(STRUCTLIST_ELEMENT_SIZE, nullptr);
    ASSERT_EQ(4 * ELEMENTS, list.size());
    for (int i = 0; i < 4; i++) {
      StructBuilder element = list.getStructElement(i * ELEMENTS);
      EXPECT_EQ(300 + i, element.getDataField<int32_t>(0 * ELEMENTS));
      EXPECT_EQ(400 + i,
          element.getPointerField(0 * POINTERS)
                 .getStruct(StructSize(1 * WORDS, 0 * POINTERS),
                            STRUCTLIST_ELEMENT_SUBSTRUCT_DEFAULT.words)
                 .getDataField<int32_t>(0 * ELEMENTS));
    }
  }

  {
    ListBuilder list = builder.getPointerField(3 * POINTERS).getList(ElementSize::POINTER, nullptr);
    ASSERT_EQ(5 * ELEMENTS, list.size());
    for (uint i = 0; i < 5; i++) {
      ListBuilder element = list.getPointerElement(i * ELEMENTS)
                                .getList(ElementSize::TWO_BYTES, nullptr);
      ASSERT_EQ((i + 1) * ELEMENTS, element.size());
      for (uint j = 0; j <= i; j++) {
        EXPECT_EQ(500u + j, element.getDataElement<uint16_t>(j * ELEMENTS));
      }
    }
  }
}

static void checkStruct(StructReader reader) {
  EXPECT_EQ(0x1011121314151617ull, reader.getDataField<uint64_t>(0 * ELEMENTS));
  EXPECT_EQ(0x20212223u, reader.getDataField<uint32_t>(2 * ELEMENTS));
  EXPECT_EQ(0x3031u, reader.getDataField<uint16_t>(6 * ELEMENTS));
  EXPECT_EQ(0x40u, reader.getDataField<uint8_t>(14 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(120 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(121 * ELEMENTS));
  EXPECT_TRUE (reader.getDataField<bool>(122 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(123 * ELEMENTS));
  EXPECT_TRUE (reader.getDataField<bool>(124 * ELEMENTS));
  EXPECT_TRUE (reader.getDataField<bool>(125 * ELEMENTS));
  EXPECT_TRUE (reader.getDataField<bool>(126 * ELEMENTS));
  EXPECT_FALSE(reader.getDataField<bool>(127 * ELEMENTS));

  {
    StructReader subStruct = reader.getPointerField(0 * POINTERS)
                                   .getStruct(SUBSTRUCT_DEFAULT.words);
    EXPECT_EQ(123u, subStruct.getDataField<uint32_t>(0 * ELEMENTS));
  }

  {
    ListReader list = reader.getPointerField(1 * POINTERS).getList(ElementSize::FOUR_BYTES, nullptr);
    ASSERT_EQ(3 * ELEMENTS, list.size());
    EXPECT_EQ(200, list.getDataElement<int32_t>(0 * ELEMENTS));
    EXPECT_EQ(201, list.getDataElement<int32_t>(1 * ELEMENTS));
    EXPECT_EQ(202, list.getDataElement<int32_t>(2 * ELEMENTS));
  }

  {
    ListReader list = reader.getPointerField(2 * POINTERS)
                            .getList(ElementSize::INLINE_COMPOSITE, nullptr);
    ASSERT_EQ(4 * ELEMENTS, list.size());
    for (int i = 0; i < 4; i++) {
      StructReader element = list.getStructElement(i * ELEMENTS);
      EXPECT_EQ(300 + i, element.getDataField<int32_t>(0 * ELEMENTS));
      EXPECT_EQ(400 + i,
          element.getPointerField(0 * POINTERS)
                 .getStruct(STRUCTLIST_ELEMENT_SUBSTRUCT_DEFAULT.words)
                 .getDataField<int32_t>(0 * ELEMENTS));
    }
  }

  {
    ListReader list = reader.getPointerField(3 * POINTERS).getList(ElementSize::POINTER, nullptr);
    ASSERT_EQ(5 * ELEMENTS, list.size());
    for (uint i = 0; i < 5; i++) {
      ListReader element = list.getPointerElement(i * ELEMENTS)
                               .getList(ElementSize::TWO_BYTES, nullptr);
      ASSERT_EQ((i + 1) * ELEMENTS, element.size());
      for (uint j = 0; j <= i; j++) {
        EXPECT_EQ(500u + j, element.getDataElement<uint16_t>(j * ELEMENTS));
      }
    }
  }
}

TEST(WireFormat, StructRoundTrip_OneSegment) {
  MallocMessageBuilder message;
  BuilderArena arena(&message);
  auto allocation = arena.allocate(1 * WORDS);
  SegmentBuilder* segment = allocation.segment;
  word* rootLocation = allocation.words;

  StructBuilder builder = PointerBuilder::getRoot(segment, nullptr, rootLocation)
      .initStruct(StructSize(2 * WORDS, 4 * POINTERS));
  setupStruct(builder);

  // word count:
  //    1  root pointer
  //    6  root struct
  //    1  sub message
  //    2  3-element int32 list
  //   13  struct list
  //         1 tag
  //        12 4x struct
  //           1 data section
  //           1 pointer section
  //           1 sub-struct
  //   11  list list
  //         5 pointers to sub-lists
  //         6 sub-lists (4x 1 word, 1x 2 words)
  // -----
  //   34
  kj::ArrayPtr<const kj::ArrayPtr<const word>> segments = arena.getSegmentsForOutput();
  ASSERT_EQ(1u, segments.size());
  EXPECT_EQ(34u, segments[0].size());

  checkStruct(builder);
  checkStruct(builder.asReader());
  checkStruct(PointerReader::getRootUnchecked(segment->getStartPtr()).getStruct(nullptr));
  checkStruct(PointerReader::getRoot(segment, nullptr, segment->getStartPtr(), 4)
      .getStruct(nullptr));
}

TEST(WireFormat, StructRoundTrip_OneSegmentPerAllocation) {
  MallocMessageBuilder message(0, AllocationStrategy::FIXED_SIZE);
  BuilderArena arena(&message);
  auto allocation = arena.allocate(1 * WORDS);
  SegmentBuilder* segment = allocation.segment;
  word* rootLocation = allocation.words;

  StructBuilder builder = PointerBuilder::getRoot(segment, nullptr, rootLocation)
      .initStruct(StructSize(2 * WORDS, 4 * POINTERS));
  setupStruct(builder);

  // Verify that we made 15 segments.
  kj::ArrayPtr<const kj::ArrayPtr<const word>> segments = arena.getSegmentsForOutput();
  ASSERT_EQ(15u, segments.size());

  // Check that each segment has the expected size.  Recall that the first word of each segment will
  // actually be a pointer to the first thing allocated within that segment.
  EXPECT_EQ( 1u, segments[ 0].size());  // root ref
  EXPECT_EQ( 7u, segments[ 1].size());  // root struct
  EXPECT_EQ( 2u, segments[ 2].size());  // sub-struct
  EXPECT_EQ( 3u, segments[ 3].size());  // 3-element int32 list
  EXPECT_EQ(10u, segments[ 4].size());  // struct list
  EXPECT_EQ( 2u, segments[ 5].size());  // struct list substruct 1
  EXPECT_EQ( 2u, segments[ 6].size());  // struct list substruct 2
  EXPECT_EQ( 2u, segments[ 7].size());  // struct list substruct 3
  EXPECT_EQ( 2u, segments[ 8].size());  // struct list substruct 4
  EXPECT_EQ( 6u, segments[ 9].size());  // list list
  EXPECT_EQ( 2u, segments[10].size());  // list list sublist 1
  EXPECT_EQ( 2u, segments[11].size());  // list list sublist 2
  EXPECT_EQ( 2u, segments[12].size());  // list list sublist 3
  EXPECT_EQ( 2u, segments[13].size());  // list list sublist 4
  EXPECT_EQ( 3u, segments[14].size());  // list list sublist 5

  checkStruct(builder);
  checkStruct(builder.asReader());
  checkStruct(PointerReader::getRoot(segment, nullptr, segment->getStartPtr(), 4)
      .getStruct(nullptr));
}

TEST(WireFormat, StructRoundTrip_MultipleSegmentsWithMultipleAllocations) {
  MallocMessageBuilder message(8, AllocationStrategy::FIXED_SIZE);
  BuilderArena arena(&message);
  auto allocation = arena.allocate(1 * WORDS);
  SegmentBuilder* segment = allocation.segment;
  word* rootLocation = allocation.words;

  StructBuilder builder = PointerBuilder::getRoot(segment, nullptr, rootLocation)
      .initStruct(StructSize(2 * WORDS, 4 * POINTERS));
  setupStruct(builder);

  // Verify that we made 6 segments.
  kj::ArrayPtr<const kj::ArrayPtr<const word>> segments = arena.getSegmentsForOutput();
  ASSERT_EQ(6u, segments.size());

  // Check that each segment has the expected size.  Recall that each object will be prefixed by an
  // extra word if its parent is in a different segment.
  EXPECT_EQ( 8u, segments[0].size());  // root ref + struct + sub
  EXPECT_EQ( 3u, segments[1].size());  // 3-element int32 list
  EXPECT_EQ(10u, segments[2].size());  // struct list
  EXPECT_EQ( 8u, segments[3].size());  // struct list substructs
  EXPECT_EQ( 8u, segments[4].size());  // list list + sublist 1,2
  EXPECT_EQ( 7u, segments[5].size());  // list list sublist 3,4,5

  checkStruct(builder);
  checkStruct(builder.asReader());
  checkStruct(PointerReader::getRoot(segment, nullptr, segment->getStartPtr(), 4)
      .getStruct(nullptr));
}

inline bool isNan(float f) { return f != f; }
inline bool isNan(double f) { return f != f; }

TEST(WireFormat, NanPatching) {
  EXPECT_EQ(0x7fc00000u, mask(kj::nan(), 0));
  EXPECT_TRUE(isNan(unmask<float>(0x7fc00000u, 0)));
  EXPECT_TRUE(isNan(unmask<float>(0x7fc00001u, 0)));
  EXPECT_TRUE(isNan(unmask<float>(0x7fc00005u, 0)));
  EXPECT_EQ(0x7fc00000u, mask(unmask<float>(0x7fc00000u, 0), 0));
  EXPECT_EQ(0x7ff8000000000000ull, mask((double)kj::nan(), 0));
  EXPECT_TRUE(isNan(unmask<double>(0x7ff8000000000000ull, 0)));
  EXPECT_TRUE(isNan(unmask<double>(0x7ff8000000000001ull, 0)));
  EXPECT_TRUE(isNan(unmask<double>(0x7ff8000000000005ull, 0)));
  EXPECT_EQ(0x7ff8000000000000ull, mask(unmask<double>(0x7ff8000000000000ull, 0), 0));
}

TEST(WireFormat, PointerReaderAccessors_DefaultAndUnchecked) {
  // Default (null) PointerReader has no segment, null location, and unlimited reads.
  PointerReader nullReader;
  EXPECT_TRUE(nullReader.getSegmentId() == kj::none);
  EXPECT_EQ(nullptr, nullReader.getLocation());
  EXPECT_EQ(0x7fffffff, nullReader.getNestingLimit());
  EXPECT_EQ(0u, nullReader.getMessageSegment(0).size());
  EXPECT_EQ(0u, nullReader.getMessageSegment(1).size());
  EXPECT_TRUE(nullReader.chargeRead(0));
  EXPECT_TRUE(nullReader.chargeRead(100));
  EXPECT_TRUE(nullReader.chargeRead(kj::maxValue));

  // Unchecked PointerReader has a non-null location, but still no segment.
  AlignedData<2> data = {{
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef
  }};
  PointerReader unchecked = PointerReader::getRootUnchecked(data.words);
  EXPECT_TRUE(unchecked.getSegmentId() == kj::none);
  EXPECT_EQ(data.words, unchecked.getLocation());
  EXPECT_EQ(0x7fffffff, unchecked.getNestingLimit());
  EXPECT_EQ(0u, unchecked.getMessageSegment(0).size());
  EXPECT_TRUE(unchecked.chargeRead(0));
  EXPECT_TRUE(unchecked.chargeRead(100));
  EXPECT_TRUE(unchecked.chargeRead(kj::maxValue));

  // Accessing a pointer field past a struct's pointerCount yields a default (null) PointerReader.
  StructReader structReader = unchecked.getStruct(nullptr);
  PointerReader missingField = structReader.getPointerField(0 * POINTERS);
  EXPECT_TRUE(missingField.getSegmentId() == kj::none);
  EXPECT_EQ(nullptr, missingField.getLocation());
  EXPECT_EQ(0u, missingField.getMessageSegment(0).size());
  EXPECT_TRUE(missingField.chargeRead(100));

  // Reading a null pointer via a schema default value yields a StructReader with no segment
  // (trusted memory) and a decremented finite nesting limit; its pointer fields inherit both.
  {
    AlignedData<2> defaultStruct = {{
      // Struct ref, offset = 0, dataSize = 0, pointerCount = 1
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
      // Pointer slot 0 (null pointer)
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    }};
    MallocMessageBuilder emptyMsg;
    emptyMsg.initRoot<AnyPointer>();
    ReaderOptions options;
    options.nestingLimit = 12;
    SegmentArrayMessageReader reader(emptyMsg.getSegmentsForOutput(), options);
    PointerReader root = PointerHelpers<AnyPointer>::getInternalReader(
        reader.getRoot<AnyPointer>());

    PointerReader defaultField = root.getStruct(defaultStruct.words).getPointerField(0 * POINTERS);
    EXPECT_TRUE(defaultField.getSegmentId() == kj::none);
    EXPECT_EQ(defaultStruct.words + 1, defaultField.getLocation());
    EXPECT_EQ(11, defaultField.getNestingLimit());
    EXPECT_EQ(0u, defaultField.getMessageSegment(0).size());
    EXPECT_TRUE(defaultField.chargeRead(kj::maxValue));
  }
}

TEST(WireFormat, PointerReaderAccessors_SingleAndMultiSegment) {
  // Force each allocation into its own segment:
  //   seg 0: root pointer
  //   seg 1: root struct (1 word data, 1 pointer)
  //   seg 2: child struct (1 word data, 1 pointer)
  //   seg 3: grandchild struct (1 word data, 0 pointers)
  MallocMessageBuilder message(0, AllocationStrategy::FIXED_SIZE);
  PointerBuilder rootBuilder = PointerHelpers<AnyPointer>::getInternalBuilder(
      message.getRoot<AnyPointer>());
  StructBuilder rootStruct = rootBuilder.initStruct(StructSize(1 * WORDS, 1 * POINTERS));
  StructBuilder childStruct = rootStruct.getPointerField(0 * POINTERS)
      .initStruct(StructSize(1 * WORDS, 1 * POINTERS));
  childStruct.getPointerField(0 * POINTERS).initStruct(StructSize(1 * WORDS, 0 * POINTERS));

  auto outputSegments = message.getSegmentsForOutput();
  ASSERT_EQ(4u, outputSegments.size());

  // Check accessors on a PointerReader backed by a BuilderArena.
  {
    PointerReader root = rootBuilder.asReader();
    EXPECT_EQ(0u, KJ_ASSERT_NONNULL(root.getSegmentId()));
    EXPECT_EQ(outputSegments[0].begin(), root.getLocation());
    EXPECT_EQ(kj::maxValue, root.getNestingLimit());
    ASSERT_TRUE(root.getCapTable() != nullptr);
    EXPECT_EQ(0u, root.getCapTable()->size());

    for (uint i = 0; i < outputSegments.size(); ++i) {
      auto seg = root.getMessageSegment(i);
      EXPECT_EQ(outputSegments[i].begin(), seg.begin());
      EXPECT_GE(seg.size(), outputSegments[i].size());
    }
    EXPECT_EQ(0u, root.getMessageSegment(outputSegments.size()).size());
    EXPECT_EQ(0u, root.getMessageSegment(kj::maxValue).size());

    PointerReader childPtr = root.getStruct(nullptr).getPointerField(0 * POINTERS);
    EXPECT_EQ(1u, KJ_ASSERT_NONNULL(childPtr.getSegmentId()));
    auto seg1 = childPtr.getMessageSegment(1);
    EXPECT_GE(childPtr.getLocation(), seg1.begin());
    EXPECT_LT(childPtr.getLocation(), seg1.end());
    EXPECT_EQ(outputSegments[0].begin(), childPtr.getMessageSegment(0).begin());
    EXPECT_EQ(outputSegments[2].begin(), childPtr.getMessageSegment(2).begin());
    EXPECT_EQ(0u, childPtr.getMessageSegment(4).size());
  }

  // Check accessors on a PointerReader backed by a ReaderArena with custom ReaderOptions.
  {
    ReaderOptions options;
    options.nestingLimit = 10;
    options.traversalLimitInWords = 1000;
    SegmentArrayMessageReader reader(outputSegments, options);

    PointerReader root = PointerHelpers<AnyPointer>::getInternalReader(
        reader.getRoot<AnyPointer>());
    EXPECT_EQ(0u, KJ_ASSERT_NONNULL(root.getSegmentId()));
    EXPECT_EQ(outputSegments[0].begin(), root.getLocation());
    EXPECT_EQ(10, root.getNestingLimit());
    ASSERT_TRUE(root.getCapTable() != nullptr);
    EXPECT_EQ(0u, root.getCapTable()->size());

    for (uint i = 0; i < outputSegments.size(); ++i) {
      auto seg = root.getMessageSegment(i);
      EXPECT_EQ(outputSegments[i].begin(), seg.begin());
      EXPECT_EQ(outputSegments[i].size(), seg.size());
    }
    EXPECT_EQ(0u, root.getMessageSegment(outputSegments.size()).size());
    EXPECT_EQ(0u, root.getMessageSegment(kj::maxValue).size());

    // Entering each struct decrements the nesting limit and locates the child pointer in its
    // own segment.
    PointerReader childPtr = root.getStruct(nullptr).getPointerField(0 * POINTERS);
    EXPECT_EQ(1u, KJ_ASSERT_NONNULL(childPtr.getSegmentId()));
    EXPECT_EQ(9, childPtr.getNestingLimit());
    EXPECT_GE(childPtr.getLocation(), outputSegments[1].begin());
    EXPECT_LT(childPtr.getLocation(), outputSegments[1].end());
    EXPECT_EQ(outputSegments[0].begin(), childPtr.getMessageSegment(0).begin());
    EXPECT_EQ(outputSegments[1].begin(), childPtr.getMessageSegment(1).begin());
    EXPECT_EQ(outputSegments[2].begin(), childPtr.getMessageSegment(2).begin());
    EXPECT_EQ(0u, childPtr.getMessageSegment(4).size());

    PointerReader grandchildPtr = childPtr.getStruct(nullptr).getPointerField(0 * POINTERS);
    EXPECT_EQ(2u, KJ_ASSERT_NONNULL(grandchildPtr.getSegmentId()));
    EXPECT_EQ(8, grandchildPtr.getNestingLimit());
    EXPECT_GE(grandchildPtr.getLocation(), outputSegments[2].begin());
    EXPECT_LT(grandchildPtr.getLocation(), outputSegments[2].end());

    // Out-of-bounds pointer field on the grandchild struct yields a null PointerReader.
    PointerReader missing = grandchildPtr.getStruct(nullptr).getPointerField(0 * POINTERS);
    EXPECT_TRUE(missing.getSegmentId() == kj::none);
    EXPECT_EQ(nullptr, missing.getLocation());
  }
}

TEST(WireFormat, PointerReaderAccessors_ChargeRead) {
  MallocMessageBuilder message;
  PointerBuilder rootBuilder = PointerHelpers<AnyPointer>::getInternalBuilder(
      message.getRoot<AnyPointer>());
  rootBuilder.initStruct(StructSize(2 * WORDS, 0 * POINTERS));
  auto segments = message.getSegmentsForOutput();

  // Throwing ReaderArena: exact boundary, zero read, and failure on exceed.
  {
    ReaderOptions options;
    options.traversalLimitInWords = 10;
    SegmentArrayMessageReader reader(segments, options);
    // MessageReader::getRoot() charges 2 words (once in getRootInternal() and once in
    // PointerReader::getRoot()), leaving 8 words.
    PointerReader root = PointerHelpers<AnyPointer>::getInternalReader(
        reader.getRoot<AnyPointer>());

    EXPECT_TRUE(root.chargeRead(0));
    EXPECT_TRUE(root.chargeRead(3));
    EXPECT_TRUE(root.chargeRead(5));
    EXPECT_TRUE(root.chargeRead(0));
    EXPECT_ANY_THROW(root.chargeRead(1));
  }

  // Large reads (> 2^29 words and max uint64_t) must execute in O(1) and not partially consume
  // the ReadLimiter when rejected.
  {
    constexpr uint64_t LARGE_LIMIT = (1ull << 30) + 10;
    ReaderOptions options;
    options.traversalLimitInWords = LARGE_LIMIT;
    SegmentArrayMessageReader reader(segments, options);
    PointerReader root = PointerHelpers<AnyPointer>::getInternalReader(
        reader.getRoot<AnyPointer>());

    // Exceeds remaining limit (LARGE_LIMIT - 2); must throw without decrementing the limiter.
    EXPECT_ANY_THROW(root.chargeRead(LARGE_LIMIT - 1));
    EXPECT_ANY_THROW(root.chargeRead(kj::maxValue));
    // Full remaining limit is still available.
    EXPECT_TRUE(root.chargeRead(LARGE_LIMIT - 2));
    EXPECT_TRUE(root.chargeRead(0));
    EXPECT_ANY_THROW(root.chargeRead(1));
  }

  // chargeRead() shares the same ReadLimiter with normal C++ PointerReader reads.
  {
    ReaderOptions options;
    // 2 words for getRoot() + 2 words for root struct = 4 words.
    options.traversalLimitInWords = 4;
    SegmentArrayMessageReader reader(segments, options);
    PointerReader root = PointerHelpers<AnyPointer>::getInternalReader(
        reader.getRoot<AnyPointer>());

    EXPECT_TRUE(root.chargeRead(1));
    // Only 1 word remains, so reading the 2-word struct now exceeds the limit.
    EXPECT_ANY_THROW(root.getStruct(nullptr));
  }

  // BuilderArena and unlimited ReaderArena (traversalLimitInWords == kj::maxValue) stay
  // unlimited even across repeated kj::maxValue charges and remain readable afterward.
  {
    PointerReader builderRoot = rootBuilder.asReader();
    EXPECT_TRUE(builderRoot.chargeRead(0));
    EXPECT_TRUE(builderRoot.chargeRead(1000));
    EXPECT_TRUE(builderRoot.chargeRead(1ull << 40));
    EXPECT_TRUE(builderRoot.chargeRead(kj::maxValue));
    EXPECT_TRUE(builderRoot.chargeRead(kj::maxValue));
    EXPECT_EQ(2 * WORDS, builderRoot.getStruct(nullptr).getDataSectionSize() / BITS_PER_WORD);
  }
  {
    ReaderOptions options;
    options.traversalLimitInWords = kj::maxValue;
    SegmentArrayMessageReader reader(segments, options);
    PointerReader root = PointerHelpers<AnyPointer>::getInternalReader(
        reader.getRoot<AnyPointer>());
    EXPECT_TRUE(root.chargeRead(kj::maxValue));
    EXPECT_TRUE(root.chargeRead(kj::maxValue));
    EXPECT_EQ(2 * WORDS, root.getStruct(nullptr).getDataSectionSize() / BITS_PER_WORD);
  }

  // Non-throwing custom Arena: chargeRead() invokes reportReadLimitReached() and returns false
  // without decrementing the limiter.
  {
    class NonThrowingArena final: public Arena {
    public:
      explicit NonThrowingArena(kj::ArrayPtr<const word> seg, uint64_t limit)
          : readLimiter(bounded(limit) * WORDS),
            segment(this, SegmentId(0), seg.begin(),
                    assumeBits<SEGMENT_WORD_COUNT_BITS>(seg.size()) * WORDS,
                    &readLimiter) {}

      SegmentReader* tryGetSegment(SegmentId id) override {
        return id == SegmentId(0) ? &segment : nullptr;
      }

      void reportReadLimitReached() override {
        ++limitReachedCount;
      }

      SegmentReader* getSegment0() { return &segment; }
      uint limitReachedCount = 0;

    private:
      ReadLimiter readLimiter;
      SegmentReader segment;
    };

    NonThrowingArena arena(segments[0], 10);
    // PointerReader::getRoot() charges 1 word, leaving 9 words.
    PointerReader root = PointerReader::getRoot(
        arena.getSegment0(), nullptr, segments[0].begin(), 64);

    EXPECT_TRUE(root.chargeRead(4));
    EXPECT_EQ(0u, arena.limitReachedCount);

    EXPECT_FALSE(root.chargeRead(6));
    EXPECT_EQ(1u, arena.limitReachedCount);

    EXPECT_FALSE(root.chargeRead(1ull << 40));
    EXPECT_EQ(2u, arena.limitReachedCount);

    // Failed charges must not have consumed the remaining 5 words.
    EXPECT_TRUE(root.chargeRead(5));
    EXPECT_EQ(2u, arena.limitReachedCount);

    EXPECT_TRUE(root.chargeRead(0));
    EXPECT_EQ(2u, arena.limitReachedCount);

    EXPECT_FALSE(root.chargeRead(1));
    EXPECT_EQ(3u, arena.limitReachedCount);

    // Unreading on a finite ReadLimiter must clamp below kj::maxValue so it can never promote a
    // finite limiter to the "unlimited" sentinel.
    constexpr uint64_t MAX_FINITE = static_cast<uint64_t>(kj::maxValue) - 1;
    NonThrowingArena nearMaxArena(segments[0], MAX_FINITE);
    PointerReader nearMaxRoot = PointerReader::getRoot(
        nearMaxArena.getSegment0(), nullptr, segments[0].begin(), 64);
    // Remaining limit is MAX_FINITE - 1. Unreading 1 reaches MAX_FINITE; unreading more (including
    // amounts that would hit kj::maxValue or overflow) clamps at MAX_FINITE.
    nearMaxArena.getSegment0()->unread(bounded(1ull) * WORDS);
    nearMaxArena.getSegment0()->unread(bounded(1ull) * WORDS);
    nearMaxArena.getSegment0()->unread(bounded(static_cast<uint64_t>(kj::maxValue)) * WORDS);

    EXPECT_FALSE(nearMaxRoot.chargeRead(kj::maxValue));
    EXPECT_EQ(1u, nearMaxArena.limitReachedCount);
    EXPECT_TRUE(nearMaxRoot.chargeRead(MAX_FINITE));
    EXPECT_EQ(1u, nearMaxArena.limitReachedCount);
    EXPECT_FALSE(nearMaxRoot.chargeRead(1));
    EXPECT_EQ(2u, nearMaxArena.limitReachedCount);

    // Unreading on an unlimited ReadLimiter leaves it unlimited.
    NonThrowingArena unlimitedArena(segments[0], kj::maxValue);
    PointerReader unlimitedRoot = PointerReader::getRoot(
        unlimitedArena.getSegment0(), nullptr, segments[0].begin(), 64);
    unlimitedArena.getSegment0()->unread(bounded(100ull) * WORDS);
    EXPECT_TRUE(unlimitedRoot.chargeRead(kj::maxValue));
    EXPECT_TRUE(unlimitedRoot.chargeRead(kj::maxValue));
    EXPECT_EQ(0u, unlimitedArena.limitReachedCount);
  }
}

}  // namespace
}  // namespace _ (private)
}  // namespace capnp
