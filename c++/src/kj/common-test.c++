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

#include "common.h"
#include "test.h"
#include <inttypes.h>
#include <type_traits>
#include <kj/compat/gtest.h>
#include <span>
#include "thread.h"

namespace kj {
namespace {

#if !KJ_ASSERT_ARRAYPTR_COUNTERS
static_assert(sizeof(ArrayPtr<byte>) == 2 * sizeof(void*),
    "Disabled ArrayPtr tracking must not change ArrayPtr's ABI.");
#endif

struct ClonesToInt { int clone() const { return 123; } };
struct ClonesToStringPtr { StringPtr clone() const { return "foo"; } };
struct NoClone {};
struct NonConstClone { int clone() { return 123; } };
struct HasCopy { HasCopy() = default; HasCopy(const HasCopy&) = default; };
struct NoCopy { NoCopy() = default; NoCopy(const NoCopy&) = delete; };
struct NonConstCopy {
  NonConstCopy() = default;
  NonConstCopy(NonConstCopy&) {}
};

static_assert(Cloneable<ClonesToInt>);
static_assert(Cloneable<ClonesToStringPtr>);
static_assert(!Cloneable<NoClone>);
static_assert(Cloneable<NonConstClone>);
static_assert(!Cloneable<const NonConstClone>);

static_assert(Copyable<int>);
static_assert(Copyable<const int>);
static_assert(Copyable<HasCopy>);
static_assert(!Copyable<NoCopy>);
static_assert(Copyable<NonConstCopy>);
static_assert(!Copyable<const NonConstCopy>);

KJ_TEST("moving ArrayPtr clears the source") {
  int values[] = {1, 2, 3};
  ArrayPtr<int> source = values;
  ArrayPtr<int> moved(kj::mv(source));

  KJ_EXPECT(source.begin() == nullptr);
  KJ_EXPECT(source.size() == 0);
  KJ_EXPECT(moved.begin() == values);
  KJ_EXPECT(moved.size() == 3);

  ArrayPtr<int> assigned;
  assigned = kj::mv(moved);
  KJ_EXPECT(moved.begin() == nullptr);
  KJ_EXPECT(moved.size() == 0);
  KJ_EXPECT(assigned.begin() == values);
  KJ_EXPECT(assigned.size() == 3);
}

constexpr bool maybeReferenceOperationsAreConstexpr() {
  int first = 1;
  int second = 2;

  Maybe<int&> maybe;
  maybe = first;
  if (&maybe.assertSome() != &first) return false;

  maybe = &second;
  if (&maybe.assertSome() != &second) return false;

  Maybe<int&> copy;
  copy = maybe;
  if (&copy.assertSome() != &second) return false;

  Maybe<int&> moved;
  moved = kj::mv(maybe);
  if (&moved.assertSome() != &second || maybe != kj::none) return false;

  Maybe<const int&> converted;
  converted = moved;
  if (&converted.assertSome() != &second) return false;

  const Maybe<const int&> constSource = first;
  converted = constSource;
  if (&converted.assertSome() != &first) return false;

  Maybe<int&> conversionSource = first;
  Maybe<const int&> moveConverted;
  moveConverted = kj::mv(conversionSource);
  if (&moveConverted.assertSome() != &first || conversionSource != kj::none) return false;

  const Maybe<const int&>& constMoved = moveConverted;
  if (&constMoved.assertSome() != &first) return false;

  Maybe<int&> empty;
  if (&empty.orDefault(first) != &first) return false;
  empty.assertNone();

  empty = moved;
  auto mapped = empty.map([](int& value) -> int& { return value; });
  if (&mapped.assertSome() != &second) return false;

  empty = kj::none;
  return empty == kj::none;
}

static_assert(maybeReferenceOperationsAreConstexpr());

constexpr bool maybeReferenceConstructionIsConstexpr() {
  int first = 1;
  int second = 2;

  Maybe<int&> defaulted;
  if (defaulted != kj::none) return false;

  Maybe<int&> fromRef = first;
  if (&fromRef.assertSome() != &first) return false;

  Maybe<int&> fromPtr(&second);
  if (&fromPtr.assertSome() != &second) return false;

  Maybe<int&> fromNullPtr(static_cast<int*>(nullptr));
  if (fromNullPtr != kj::none) return false;

  Maybe<int&> fromNone(kj::none);
  if (fromNone != kj::none) return false;

  Maybe<int&> copied(fromRef);
  if (&copied.assertSome() != &first) return false;

  Maybe<int&> moveSource = second;
  Maybe<int&> moved(kj::mv(moveSource));
  if (&moved.assertSome() != &second || moveSource != kj::none) return false;

  Maybe<const int&> convertedCopy(copied);
  if (&convertedCopy.assertSome() != &first) return false;

  const Maybe<const int&> constSource = second;
  Maybe<const int&> convertedConstCopy(constSource);
  if (&convertedConstCopy.assertSome() != &second) return false;

  Maybe<int&> convertMoveSource = first;
  Maybe<const int&> convertedMove(kj::mv(convertMoveSource));
  if (&convertedMove.assertSome() != &first || convertMoveSource != kj::none) return false;

  return true;
}

static_assert(maybeReferenceConstructionIsConstexpr());

constexpr bool maybeReferenceAccessorsAreConstexpr() {
  int first = 1;
  int second = 2;

  Maybe<int&> maybe = first;
  const Maybe<int&>& constMaybe = maybe;
  Maybe<int&> empty;
  const Maybe<int&>& constEmpty = empty;

  // All four assertSome() ref-qualified overloads.
  if (&maybe.assertSome() != &first) return false;
  if (&constMaybe.assertSome() != &first) return false;
  if (&kj::mv(maybe).assertSome() != &first) return false;
  if (&kj::mv(constMaybe).assertSome() != &first) return false;

  constEmpty.assertNone();

  // Both orDefault() overloads, for the some and none cases.
  if (&maybe.orDefault(second) != &first) return false;
  if (&constMaybe.orDefault(second) != &first) return false;
  if (&empty.orDefault(second) != &second) return false;
  if (&constEmpty.orDefault(second) != &second) return false;

  // Both map() overloads, for the some and none cases.
  auto mappedConst = constMaybe.map([](const int& value) -> const int& { return value; });
  if (&mappedConst.assertSome() != &first) return false;
  if (empty.map([](int& value) -> int& { return value; }) != kj::none) return false;
  if (constEmpty.map([](const int& value) -> const int& { return value; }) != kj::none) {
    return false;
  }

  // KJ_IF_SOME (i.e. _::readMaybe()) works during constant evaluation.
  KJ_IF_SOME(value, maybe) {
    if (&value != &first) return false;
  } else {
    return false;
  }
  KJ_IF_SOME(value, constMaybe) {
    if (&value != &first) return false;
  } else {
    return false;
  }
  KJ_IF_SOME(value, kj::mv(maybe)) {
    if (&value != &first) return false;
  } else {
    return false;
  }
  KJ_IF_SOME(value, empty) {
    (void)value;
    return false;
  }

  int* pointer = &second;
  KJ_IF_SOME(value, pointer) {
    if (&value != &second) return false;
  } else {
    return false;
  }
  int* nullPointer = nullptr;
  KJ_IF_SOME(value, nullPointer) {
    (void)value;
    return false;
  }

  return true;
}

static_assert(maybeReferenceAccessorsAreConstexpr());

KJ_ASSERT_CAN_MEMCPY(char);
KJ_ASSERT_CAN_MEMCPY(byte);

KJ_TEST("kj::size() on native arrays") {
  int arr[] = {12, 34, 56, 78};

  size_t expected = 0;
  for (size_t i: indices(arr)) {
    KJ_EXPECT(i == expected++);
  }
  KJ_EXPECT(expected == 4u);
}

class Foo {
public:
  KJ_DISALLOW_COPY_AND_MOVE(Foo);
  virtual ~Foo() {}
protected:
  Foo() = default;
};

class Bar: public Foo {
public:
  Bar() = default;
  KJ_DISALLOW_COPY_AND_MOVE(Bar);
  virtual ~Bar() {}
};

class Baz: public Foo {
public:
  Baz() = delete;
  KJ_DISALLOW_COPY_AND_MOVE(Baz);
  virtual ~Baz() {}
};

TEST(Common, Downcast) {
  Bar bar;
  Foo& foo = bar;

  EXPECT_EQ(&bar, &downcast<Bar>(foo));
#if defined(KJ_DEBUG) && !KJ_NO_RTTI
  KJ_EXPECT_THROW_MESSAGE("Value cannot be downcast", (void)downcast<Baz>(foo));
#endif

#if KJ_NO_RTTI
  EXPECT_TRUE(dynamicDowncastIfAvailable<Bar>(foo) == kj::none);
  EXPECT_TRUE(dynamicDowncastIfAvailable<Baz>(foo) == kj::none);
#else
  KJ_IF_SOME(m, dynamicDowncastIfAvailable<Bar>(foo)) {
    EXPECT_EQ(&bar, &m);
  } else {
    KJ_FAIL_ASSERT("Dynamic downcast returned null.");
  }
  EXPECT_TRUE(dynamicDowncastIfAvailable<Baz>(foo) == kj::none);
#endif
}

TEST(Common, MinMax) {
  EXPECT_EQ(5, kj::min(5, 9));
  EXPECT_EQ(5, kj::min(9, 5));
  EXPECT_EQ(5, kj::min(5, 5));
  EXPECT_EQ(9, kj::max(5, 9));
  EXPECT_EQ(9, kj::max(9, 5));
  EXPECT_EQ(5, kj::min(5, 5));

  // Hey look, we can handle the types mismatching.  Eat your heart out, std.
  EXPECT_EQ(5, kj::min(5, 'a'));
  EXPECT_EQ(5, kj::min('a', 5));
  EXPECT_EQ('a', kj::max(5, 'a'));
  EXPECT_EQ('a', kj::max('a', 5));

  EXPECT_EQ('a', kj::min(1234567890123456789ll, 'a'));
  EXPECT_EQ('a', kj::min('a', 1234567890123456789ll));
  EXPECT_EQ(1234567890123456789ll, kj::max(1234567890123456789ll, 'a'));
  EXPECT_EQ(1234567890123456789ll, kj::max('a', 1234567890123456789ll));
}

TEST(Common, MinMaxValue) {
  EXPECT_EQ(0x7f, int8_t(maxValue));
  EXPECT_EQ(0xffu, uint8_t(maxValue));
  EXPECT_EQ(0x7fff, int16_t(maxValue));
  EXPECT_EQ(0xffffu, uint16_t(maxValue));
  EXPECT_EQ(0x7fffffff, int32_t(maxValue));
  EXPECT_EQ(0xffffffffu, uint32_t(maxValue));
  EXPECT_EQ(0x7fffffffffffffffll, int64_t(maxValue));
  EXPECT_EQ(0xffffffffffffffffull, uint64_t(maxValue));

  EXPECT_EQ(-0x80, int8_t(minValue));
  EXPECT_EQ(0, uint8_t(minValue));
  EXPECT_EQ(-0x8000, int16_t(minValue));
  EXPECT_EQ(0, uint16_t(minValue));
  EXPECT_EQ(-0x80000000, int32_t(minValue));
  EXPECT_EQ(0, uint32_t(minValue));
  EXPECT_EQ((int64_t)0x8000000000000000ll, int64_t(minValue));
  EXPECT_EQ(0, uint64_t(minValue));

  double f = inf();
  EXPECT_TRUE(f * 2 == f);

  f = nan();
  EXPECT_FALSE(f == f);

  // `char`'s signedness is platform-specific.
  EXPECT_LE(char(minValue), '\0');
  EXPECT_GE(char(maxValue), '\x7f');
}

TEST(Common, Defer) {
  uint i = 0;
  uint j = 1;
  bool k = false;

  {
    KJ_DEFER(++i);
    KJ_DEFER(j += 3; k = true);
    EXPECT_EQ(0u, i);
    EXPECT_EQ(1u, j);
    EXPECT_FALSE(k);
  }

  EXPECT_EQ(1u, i);
  EXPECT_EQ(4u, j);
  EXPECT_TRUE(k);
}

TEST(Common, CanConvert) {
  static_assert(canConvert<long, int>(), "failure");
  static_assert(!canConvert<long, void*>(), "failure");

  struct Super {};
  struct Sub: public Super {};

  static_assert(canConvert<Sub, Super>(), "failure");
  static_assert(!canConvert<Super, Sub>(), "failure");
  static_assert(canConvert<Sub*, Super*>(), "failure");
  static_assert(!canConvert<Super*, Sub*>(), "failure");

  static_assert(canConvert<void*, const void*>(), "failure");
  static_assert(!canConvert<const void*, void*>(), "failure");
}

struct CfBase { virtual ~CfBase() noexcept(false) {} };
struct CfDerived: public CfBase {};
struct CfPrivateDerived: private CfBase {};
struct CfExplicit { explicit CfExplicit(int) {} };
struct CfAggregate { int a; };
struct CfThrowingDtor { CfThrowingDtor(int) {} ~CfThrowingDtor() noexcept(false) {} };

KJ_TEST("ConstructibleFrom uses direct-initialization semantics") {
  // Ordinary conversions.
  static_assert(_::ConstructibleFrom<int, int>);
  static_assert(_::ConstructibleFrom<int, long>);
  static_assert(_::ConstructibleFrom<long, int&>);
  static_assert(_::ConstructibleFrom<int&, int&>);
  static_assert(_::ConstructibleFrom<const int&, int&>);
  static_assert(_::ConstructibleFrom<const int&, long>);
  static_assert(_::ConstructibleFrom<int&&, int>);
  static_assert(_::ConstructibleFrom<CfBase*, CfDerived*>);
  static_assert(_::ConstructibleFrom<CfBase&, CfDerived&>);
  static_assert(_::ConstructibleFrom<const void*, int*>);
  static_assert(_::ConstructibleFrom<CfExplicit, int>);
  static_assert(_::ConstructibleFrom<CfAggregate, CfAggregate&>);
  static_assert(_::ConstructibleFrom<CfThrowingDtor, int>);

  // Conversions only a C-style cast would perform.
  static_assert(!_::ConstructibleFrom<int&, const int&>);          // const_cast
  static_assert(!_::ConstructibleFrom<int*, const int*>);          // const_cast
  static_assert(!_::ConstructibleFrom<int&, long&>);               // reinterpret_cast
  static_assert(!_::ConstructibleFrom<long, int*>);                // reinterpret_cast
  static_assert(!_::ConstructibleFrom<void*, int>);                // reinterpret_cast
  static_assert(!_::ConstructibleFrom<CfDerived*, CfBase*>);       // static_cast downcast
  static_assert(!_::ConstructibleFrom<CfDerived&, CfBase&>);       // static_cast downcast
  static_assert(!_::ConstructibleFrom<CfBase*, CfPrivateDerived*>);  // inaccessible base
  static_assert(!_::ConstructibleFrom<int&, int>);
  static_assert(!_::ConstructibleFrom<int&&, int&>);

  // Constraints built on ConstructibleFrom reject these as well.
  static_assert(!canConvert<CfBase*, _::NullableValue<CfDerived*>>());
  static_assert(!_::ConstructibleFrom<_::NullableValue<CfDerived*>, CfBase*>);
  static_assert(_::ConstructibleFrom<_::NullableValue<CfBase*>, CfDerived*>);
  static_assert(!_::NoThrowConstructibleFrom<int&, const int&>);
  static_assert(!_::NoThrowConstructibleFrom<CfDerived*, CfBase*>);
}

KJ_TEST("ImplicitlyConstructibleFrom excludes explicit conversions") {
  struct ImplicitConstructor {
    ImplicitConstructor(int);
  };
  struct ExplicitConstructor {
    explicit ExplicitConstructor(int);
  };
  struct ImplicitConversion {
    operator int() const;
  };
  struct ExplicitConversion {
    explicit operator int() const;
  };
  struct MutableConversion {
    operator int() &;
  };
  struct ImmovableConversion {
    KJ_DISALLOW_COPY_AND_MOVE(ImmovableConversion);
    operator int() &&;
  };
  struct MoveOnly {
    MoveOnly() = default;
    KJ_DISALLOW_COPY(MoveOnly);
    MoveOnly(MoveOnly&&) = default;
  };
  struct PrivateConstructor {
  private:
    PrivateConstructor(int);
  };

  static_assert(_::ConstructibleFrom<ImplicitConstructor, int>);
  static_assert(_::ImplicitlyConstructibleFrom<ImplicitConstructor, int>);
  static_assert(_::ConstructibleFrom<ExplicitConstructor, int>);
  static_assert(!_::ImplicitlyConstructibleFrom<ExplicitConstructor, int>);
  static_assert(_::ConstructibleFrom<int, ImplicitConversion>);
  static_assert(_::ImplicitlyConstructibleFrom<int, ImplicitConversion>);
  static_assert(_::ConstructibleFrom<int, ExplicitConversion>);
  static_assert(!_::ImplicitlyConstructibleFrom<int, ExplicitConversion>);

  // Direct initialization can invoke a converting constructor and an implicit conversion
  // operator, but an implicit conversion sequence cannot contain both.
  static_assert(_::ConstructibleFrom<ImplicitConstructor, ImplicitConversion>);
  static_assert(!_::ImplicitlyConstructibleFrom<ImplicitConstructor, ImplicitConversion>);

  static_assert(_::ImplicitlyConstructibleFrom<int, MutableConversion&>);
  static_assert(!_::ImplicitlyConstructibleFrom<int, const MutableConversion&>);
  static_assert(!_::ImplicitlyConstructibleFrom<int, MutableConversion>);
  static_assert(_::ImplicitlyConstructibleFrom<int, ImmovableConversion>);
  static_assert(_::ImplicitlyConstructibleFrom<MoveOnly, MoveOnly>);
  static_assert(!_::ImplicitlyConstructibleFrom<MoveOnly, MoveOnly&>);
  static_assert(!_::ImplicitlyConstructibleFrom<MoveOnly, const MoveOnly&>);
  static_assert(!_::ImplicitlyConstructibleFrom<PrivateConstructor, int>);
  static_assert(_::ImplicitlyConstructibleFrom<const int&, int&>);
  static_assert(!_::ImplicitlyConstructibleFrom<int&, const int&>);
  static_assert(!_::ImplicitlyConstructibleFrom<void*, int>);
}

KJ_TEST("isNoThrowMoveConstructible") {
  static_assert(_::NoThrowConstructibleFrom<int, int>);

  struct ExplicitThrowingInt {
    ExplicitThrowingInt(int) noexcept(false) {}
  };
  static_assert(!_::NoThrowConstructibleFrom<ExplicitThrowingInt, int>);

  // T == U cases
  static_assert(isNoThrowMoveConstructible<int>());
  static_assert(isNoThrowMoveConstructible<int&>());
  static_assert(isNoThrowMoveConstructible<int*>());

  struct ImplicitMove {};
  static_assert(isNoThrowMoveConstructible<ImplicitMove>());

  struct ExplicitNoThrowMove {
    ExplicitNoThrowMove() = default;
    ExplicitNoThrowMove(ExplicitNoThrowMove&&) noexcept = default;
  };
  static_assert(isNoThrowMoveConstructible<ExplicitNoThrowMove>());

  struct ExplicitThrowingMove {
    ExplicitThrowingMove() = default;
    ExplicitThrowingMove(ExplicitThrowingMove&&) noexcept(false) {}
  };
  static_assert(!isNoThrowMoveConstructible<ExplicitThrowingMove>());
  static_assert(isNoThrowMoveConstructible<ExplicitThrowingMove&>());
  static_assert(isNoThrowMoveConstructible<ExplicitThrowingMove*>());

  struct CopyOnlyNoThrow {
    CopyOnlyNoThrow() = default;
    CopyOnlyNoThrow(const CopyOnlyNoThrow&) noexcept {}
  };
  static_assert(isNoThrowMoveConstructible<CopyOnlyNoThrow>());

  struct CopyOnlyThrowing {
    CopyOnlyThrowing() = default;
    CopyOnlyThrowing(const CopyOnlyThrowing&) noexcept(false) {}
  };
  static_assert(!isNoThrowMoveConstructible<CopyOnlyThrowing>());

  struct ThrowingDestructor {
    ThrowingDestructor() = default;
    ThrowingDestructor(ThrowingDestructor&&) noexcept = default;
    ~ThrowingDestructor() noexcept(false) {}
  };
  // this is where we intentionally differ from std
  static_assert(isNoThrowMoveConstructible<ThrowingDestructor>());
  static_assert(!std::is_nothrow_move_constructible_v<ThrowingDestructor>);

  // T != U

  struct Source {};

  struct NoThrowFromSource {
    NoThrowFromSource(Source&&) noexcept {}
  };
  static_assert(isNoThrowMoveConstructible<NoThrowFromSource, Source>());

  struct ThrowingFromSource {
    ThrowingFromSource(Source&&) noexcept(false) {}
  };
  static_assert(!isNoThrowMoveConstructible<ThrowingFromSource, Source>());

  struct NoThrowCopyFromSource {
    NoThrowCopyFromSource(const Source&) noexcept {}
  };
  static_assert(isNoThrowMoveConstructible<NoThrowCopyFromSource, const Source&>());

  struct ThrowingCopyFromSource {
    ThrowingCopyFromSource(const Source&) noexcept(false) {}
  };
  static_assert(!isNoThrowMoveConstructible<ThrowingCopyFromSource, const Source&>());

  struct CrossTypeThrowingDestructor {
    CrossTypeThrowingDestructor(Source&&) noexcept {}
    ~CrossTypeThrowingDestructor() noexcept(false) {}
  };
  static_assert(isNoThrowMoveConstructible<CrossTypeThrowingDestructor, Source>());
  static_assert(!std::is_nothrow_constructible_v<CrossTypeThrowingDestructor, Source&&>);
}

TEST(Common, ArrayAsBytes) {
  uint32_t raw[] = { 0x12345678u, 0x9abcdef0u };

  ArrayPtr<uint32_t> array = raw;
  ASSERT_EQ(2, array.size());
  EXPECT_EQ(0x12345678u, array[0]);
  EXPECT_EQ(0x9abcdef0u, array[1]);

  {
    ArrayPtr<byte> bytes = array.asBytes();
    ASSERT_EQ(8, bytes.size());

    if (bytes[0] == '\x12') {
      // big-endian
      EXPECT_EQ(0x12u, bytes[0]);
      EXPECT_EQ(0x34u, bytes[1]);
      EXPECT_EQ(0x56u, bytes[2]);
      EXPECT_EQ(0x78u, bytes[3]);
      EXPECT_EQ(0x9au, bytes[4]);
      EXPECT_EQ(0xbcu, bytes[5]);
      EXPECT_EQ(0xdeu, bytes[6]);
      EXPECT_EQ(0xf0u, bytes[7]);
    } else {
      // little-endian
      EXPECT_EQ(0x12u, bytes[3]);
      EXPECT_EQ(0x34u, bytes[2]);
      EXPECT_EQ(0x56u, bytes[1]);
      EXPECT_EQ(0x78u, bytes[0]);
      EXPECT_EQ(0x9au, bytes[7]);
      EXPECT_EQ(0xbcu, bytes[6]);
      EXPECT_EQ(0xdeu, bytes[5]);
      EXPECT_EQ(0xf0u, bytes[4]);
    }
  }

  {
    ArrayPtr<char> chars = array.asChars();
    ASSERT_EQ(8, chars.size());

    if (chars[0] == '\x12') {
      // big-endian
      EXPECT_EQ('\x12', chars[0]);
      EXPECT_EQ('\x34', chars[1]);
      EXPECT_EQ('\x56', chars[2]);
      EXPECT_EQ('\x78', chars[3]);
      EXPECT_EQ('\x9a', chars[4]);
      EXPECT_EQ('\xbc', chars[5]);
      EXPECT_EQ('\xde', chars[6]);
      EXPECT_EQ('\xf0', chars[7]);
    } else {
      // little-endian
      EXPECT_EQ('\x12', chars[3]);
      EXPECT_EQ('\x34', chars[2]);
      EXPECT_EQ('\x56', chars[1]);
      EXPECT_EQ('\x78', chars[0]);
      EXPECT_EQ('\x9a', chars[7]);
      EXPECT_EQ('\xbc', chars[6]);
      EXPECT_EQ('\xde', chars[5]);
      EXPECT_EQ('\xf0', chars[4]);
    }
  }

  ArrayPtr<const uint32_t> constArray = array;

  {
    ArrayPtr<const byte> bytes = constArray.asBytes();
    ASSERT_EQ(8, bytes.size());

    if (bytes[0] == '\x12') {
      // big-endian
      EXPECT_EQ(0x12u, bytes[0]);
      EXPECT_EQ(0x34u, bytes[1]);
      EXPECT_EQ(0x56u, bytes[2]);
      EXPECT_EQ(0x78u, bytes[3]);
      EXPECT_EQ(0x9au, bytes[4]);
      EXPECT_EQ(0xbcu, bytes[5]);
      EXPECT_EQ(0xdeu, bytes[6]);
      EXPECT_EQ(0xf0u, bytes[7]);
    } else {
      // little-endian
      EXPECT_EQ(0x12u, bytes[3]);
      EXPECT_EQ(0x34u, bytes[2]);
      EXPECT_EQ(0x56u, bytes[1]);
      EXPECT_EQ(0x78u, bytes[0]);
      EXPECT_EQ(0x9au, bytes[7]);
      EXPECT_EQ(0xbcu, bytes[6]);
      EXPECT_EQ(0xdeu, bytes[5]);
      EXPECT_EQ(0xf0u, bytes[4]);
    }
  }

  {
    ArrayPtr<const char> chars = constArray.asChars();
    ASSERT_EQ(8, chars.size());

    if (chars[0] == '\x12') {
      // big-endian
      EXPECT_EQ('\x12', chars[0]);
      EXPECT_EQ('\x34', chars[1]);
      EXPECT_EQ('\x56', chars[2]);
      EXPECT_EQ('\x78', chars[3]);
      EXPECT_EQ('\x9a', chars[4]);
      EXPECT_EQ('\xbc', chars[5]);
      EXPECT_EQ('\xde', chars[6]);
      EXPECT_EQ('\xf0', chars[7]);
    } else {
      // little-endian
      EXPECT_EQ('\x12', chars[3]);
      EXPECT_EQ('\x34', chars[2]);
      EXPECT_EQ('\x56', chars[1]);
      EXPECT_EQ('\x78', chars[0]);
      EXPECT_EQ('\x9a', chars[7]);
      EXPECT_EQ('\xbc', chars[6]);
      EXPECT_EQ('\xde', chars[5]);
      EXPECT_EQ('\xf0', chars[4]);
    }
  }
}

KJ_TEST("ArrayPtr write") {
  int raw[] = {0, 0, 0, 0, 0};
  ArrayPtr<int> head = raw;

  int first[] = {1, 2};
  head.write(arrayPtr(first));

  int expectedAfterFirst[] = {1, 2, 0, 0, 0};
  KJ_EXPECT(arrayPtr(raw) == arrayPtr(expectedAfterFirst));
  KJ_EXPECT(head.begin() == raw + 2);
  KJ_EXPECT(head.size() == 3);

  int second[] = {3, 4, 5};
  head.write(arrayPtr(second));

  int expectedAfterSecond[] = {1, 2, 3, 4, 5};
  KJ_EXPECT(arrayPtr(raw) == arrayPtr(expectedAfterSecond));
  KJ_EXPECT(head.begin() == raw + 5);
  KJ_EXPECT(head.size() == 0);
}

KJ_TEST("ArrayPtr write bounds check") {
  int raw[] = {9, 9, 9};
  ArrayPtr<int> head = raw;
  int source[] = {1, 2, 3, 4};

  KJ_EXPECT_THROW_MESSAGE("Out-of-bounds", head.write(arrayPtr(source)));

  int expected[] = {9, 9, 9};
  KJ_EXPECT(arrayPtr(raw) == arrayPtr(expected));
  KJ_EXPECT(head.begin() == raw);
  KJ_EXPECT(head.size() == 3);
}

KJ_TEST("ArrayPtr write pieces") {
  int raw[] = {0, 0, 0, 0, 0, 0};
  ArrayPtr<int> head = raw;
  int first[] = {1, 2};
  int second[] = {3};
  int third[] = {4, 5};
  ArrayPtr<const int> pieces[] = {arrayPtr(first), arrayPtr(second), arrayPtr(third)};

  head.write(arrayPtr(pieces));

  int expected[] = {1, 2, 3, 4, 5, 0};
  KJ_EXPECT(arrayPtr(raw) == arrayPtr(expected));
  KJ_EXPECT(head.begin() == raw + 5);
  KJ_EXPECT(head.size() == 1);
}

KJ_TEST("ArrayPtr write pieces bounds check") {
  int raw[] = {9, 9, 9, 9};
  ArrayPtr<int> head = raw;
  int first[] = {1, 2};
  int second[] = {3, 4, 5};
  int third[] = {6};
  ArrayPtr<const int> pieces[] = {arrayPtr(first), arrayPtr(second), arrayPtr(third)};

  KJ_EXPECT_THROW_MESSAGE("Out-of-bounds", head.write(arrayPtr(pieces)));

  int expected[] = {1, 2, 9, 9};
  KJ_EXPECT(arrayPtr(raw) == arrayPtr(expected));
  KJ_EXPECT(head.begin() == raw + 2);
  KJ_EXPECT(head.size() == 2);
}

enum TestOrdering {
  UNORDERED,
  EQUAL,
  LESS,
  GREATER,
  NOTEQUAL,
};

template<typename A, typename B>
void verifyEqualityComparisons(A a, B b, TestOrdering ord) {
  const bool expectedEq = ord == EQUAL;
  KJ_EXPECT((a == b) == expectedEq);
  KJ_EXPECT((b == a) == expectedEq);
  KJ_EXPECT((a != b) == !expectedEq);
  KJ_EXPECT((b != a) == !expectedEq);
}

template<typename T>
void strongComparisonsTests(T a, T b, TestOrdering ord) {
  const bool expectedEq = ord == EQUAL;
  const bool expectedLT = ord == LESS;
  verifyEqualityComparisons(a, b, ord);
  KJ_EXPECT((a <= b) == (expectedEq || expectedLT));
  KJ_EXPECT((b <= a) == !expectedLT);
  KJ_EXPECT((a >= b) == !expectedLT);
  KJ_EXPECT((b >= a) == (expectedEq || expectedLT));
  KJ_EXPECT((a < b) == expectedLT);
  KJ_EXPECT((b < a) == !(expectedEq || expectedLT));
  KJ_EXPECT((a > b) == !(expectedEq || expectedLT));
  KJ_EXPECT((b > a) == expectedLT);
}

template<typename A, typename B>
struct ArrayComparisonTest {
  Array<A> left;
  Array<B> right;
  TestOrdering expectedResult;
  ArrayComparisonTest(std::initializer_list<A> left, std::initializer_list<B> right, TestOrdering expectedResult) :
    left(heapArray(left)), right(heapArray(right)), expectedResult(expectedResult) {}

  template<size_t N, size_t M>
  ArrayComparisonTest(A (&left) [N], B(&right) [M], TestOrdering expectedResult) :
    left(heapArray(left, N)), right(heapArray(right, M)), expectedResult(expectedResult) {}

};

KJ_TEST("ArrayPtr comparators for nullptr type") {
  verifyEqualityComparisons(ArrayPtr<const int>({}), nullptr, EQUAL);
  verifyEqualityComparisons(ArrayPtr<const int>({123}), nullptr, GREATER);
}

KJ_TEST("ArrayPtr comparators for same int type") {
  using Test = ArrayComparisonTest<const int, const int>;
  Test testCases[] = {
    {{1,2}, {1,2}, EQUAL},
    {{1,2}, {1,3}, LESS},
    {{1,3}, {1,2}, GREATER},
    {{1}  , {1,2}, LESS},
    {{2}  , {1,2}, GREATER},
    {{257,258}, {257,258}, EQUAL},
    {{0xFF,0xFF}, {0x101,0xFF}, LESS},
    {{0xFF,0x101}, {0xFF,0xFF}, GREATER},
    {{0xFF}  , {0xFF,0x101}, LESS},
    {{0x101}  , {0xFF,0x101}, GREATER},
    {{-1,-2}, {-1,-2}, EQUAL},
    {{-1,-3}, {-1,-2}, LESS},
    {{-1,-2}, {-1,-3}, GREATER},
    {{-1}  , {-1,-2}, LESS},
    {{-1}  , {-2,-3}, GREATER},
    {{-1,1}, {-1,1}, EQUAL},
    {{-1,-1}, {-1,1}, LESS},
    {{-1,1}, {-1,-1}, GREATER},
    {{-1}  , {1,-2}, LESS},
    {{1}  , {-1,2}, GREATER},
  };

  for (auto const& testCase : testCases) {
    strongComparisonsTests(testCase.left.asPtr(), testCase.right.asPtr(), testCase.expectedResult);
  }
}
KJ_TEST("ArrayPtr comparators for same int type") {
  using Test = ArrayComparisonTest<const unsigned int, const unsigned int>;
  Test testCases[] = {
    {{1,2}, {1,2}, EQUAL},
    {{1,2}, {1,3}, LESS},
    {{1,3}, {1,2}, GREATER},
    {{1}  , {1,2}, LESS},
    {{2}  , {1,2}, GREATER},
    {{257,258}, {257,258}, EQUAL},
    {{0xFF,0xFF}, {0x101,0xFF}, LESS},
    {{0xFF,0x101}, {0xFF,0xFF}, GREATER},
    {{0xFF}  , {0xFF,0x101}, LESS},
    {{0x101}  , {0xFF,0x101}, GREATER},
    {{0x101}  , {0xFF}, GREATER},
  };

  for (auto const& testCase : testCases) {
    strongComparisonsTests(testCase.left.asPtr(), testCase.right.asPtr(), testCase.expectedResult);
  }
}

KJ_TEST("ArrayPtr equality comparisons for different int type") {
  using Test = ArrayComparisonTest<const int, const short>;
  Test testCases[] = {
    {{1,2}, {1,2}, EQUAL},
    {{1,2}, {1,3}, LESS},
    {{1,3}, {1,2}, GREATER},
    {{1}  , {1,2}, LESS},
    {{2}  , {1,2}, GREATER},
  };

  for (auto const& testCase : testCases) {
    verifyEqualityComparisons(testCase.left.asPtr(), testCase.right.asPtr(), testCase.expectedResult);
  }
}

KJ_TEST("ArrayPtr comparators for doubles (testing partial orderings)") {
  using Test = ArrayComparisonTest<const double, const double>;
  const double d = nan();
  Test testCases[] = {
    {{0.0}, {0.0}, EQUAL},
    {{1.0}, {0.0}, NOTEQUAL},
    {{0.0}, {1.0}, NOTEQUAL},
    {{0,0, 0.0}, {0.0}, NOTEQUAL},
    {{0.0, 0.0}, {1.0}, NOTEQUAL},
    {{d}, {d}, UNORDERED},
  };

  for (auto const& testCase : testCases) {
    verifyEqualityComparisons(testCase.left.asPtr(), testCase.right.asPtr(), testCase.expectedResult);
  }
}

KJ_TEST("ArrayPtr comparator for arrays of the same string type") {
  using TestCase = ArrayComparisonTest<const StringPtr, const StringPtr>;
  TestCase testCases[] = {
    {{"foo", "bar"}, {"foo", "bar"}, EQUAL},
    {{"foo", "bar"}, {"foo", "baz"}, LESS},
    {{"foo", "bar"}, {"foo"       }, GREATER},
  };

  for (auto const& testCase : testCases) {
    strongComparisonsTests(testCase.left.asPtr(), testCase.right.asPtr(), testCase.expectedResult);
  }
}

KJ_TEST("ArrayPtr equality comparisons for UTF-8") {
  using TestCase = ArrayComparisonTest<const char, const char>;

  TestCase testCases[] = {
    {"hello", "żółć", LESS},
  };

  for (auto const& testCase : testCases) {
    strongComparisonsTests(testCase.left.asPtr(), testCase.right.asPtr(), testCase.expectedResult);
    strongComparisonsTests(testCase.left.asBytes(), testCase.right.asBytes(), testCase.expectedResult);
  }
}

KJ_TEST("ArrayPtr equality for arrays of different string types") {
  using Test = ArrayComparisonTest<const StringPtr, const char* const>;
  Test testCases[] = {
    {{"foo", "bar"}, {"foo", "bar"}, EQUAL},
    {{"foo", "bar"}, {"foo", "baz"}, LESS},
    {{"foo", "bar"}, {"foo"       }, GREATER},
  };

  for (auto const& testCase : testCases) {
    verifyEqualityComparisons(testCase.left.asPtr(), testCase.right.asPtr(), testCase.expectedResult);
  }
}

KJ_TEST("asBytes Tests") {
  const char helloMessage[] = "helloThere";

  // Use size to specify
  {
    auto helloPtr = kj::asBytes(helloMessage, 5);
    static_assert(isSameType<decltype(helloPtr), ArrayPtr<const byte>>());
    KJ_EXPECT(helloPtr.size(), 5);
    KJ_EXPECT(memcmp(helloPtr.begin(), helloMessage, 5) == 0);
  }

  // Use begin and end
  {
    auto helloPtr = kj::asBytes(helloMessage, helloMessage + 5);
    static_assert(isSameType<decltype(helloPtr), ArrayPtr<const byte>>());
    KJ_EXPECT(helloPtr.size(), 5);
    KJ_EXPECT(memcmp(helloPtr.begin(), helloMessage, 5) == 0);
  }

  // Check struct to ArrayPtr<byte>
  {
    struct Foo {
      size_t i = 0;
      size_t j = 1;
    };
    const Foo foo {};
    auto fooBytesPtr = asBytes(foo);
    static_assert(isSameType<decltype(fooBytesPtr), ArrayPtr<const byte>>());
    KJ_EXPECT(fooBytesPtr.size(), sizeof(Foo));
    KJ_EXPECT(memcmp(fooBytesPtr.begin(), &foo, sizeof(Foo)) == 0);
  }
  {
    const int simpleInts[] = {0, 100, 200, 300, -100};
    auto simpleIntsPtr = asBytes(simpleInts);
    static_assert(isSameType<decltype(simpleIntsPtr), ArrayPtr<const byte>>());
    KJ_EXPECT(simpleIntsPtr.size(), sizeof(simpleInts));
    KJ_EXPECT(memcmp(simpleIntsPtr.begin(), simpleInts, sizeof(simpleInts)) == 0);
  }
}

KJ_TEST("kj::range()") {
  uint expected = 5;
  for (uint i: range(5, 10)) {
    KJ_EXPECT(i == expected++);
  }
  KJ_EXPECT(expected == 10);

  expected = 0;
  for (uint i: range(0, 8)) {
    KJ_EXPECT(i == expected++);
  }
  KJ_EXPECT(expected == 8);
}

KJ_TEST("kj::defer()") {
  {
    // rvalue reference
    bool executed = false;
    {
      auto deferred = kj::defer([&executed]() {
        executed = true;
      });
      KJ_EXPECT(!executed);
    }

    KJ_EXPECT(executed);
  }

  {
    // lvalue reference
    bool executed = false;
    auto executor = [&executed]() {
      executed = true;
    };

    {
      auto deferred = kj::defer(executor);
      KJ_EXPECT(!executed);
    }

    KJ_EXPECT(executed);
  }

  {
    // Cancellation via `cancel()`.
    bool executed = false;
    {
      auto deferred = kj::defer([&executed]() {
        executed = true;
      });
      KJ_EXPECT(!executed);

      // Cancel and release the functor.
      deferred.cancel();
      KJ_EXPECT(!executed);
    }

    KJ_EXPECT(!executed);
  }

  {
    // Execution via `run()`.
    size_t runCount = 0;
    {
      auto deferred = kj::defer([&runCount](){
        ++runCount;
      });

      // Run and release the functor.
      deferred.run();
      KJ_EXPECT(runCount == 1);
    }

    // `deferred` is already been run, so nothing is run when we destruct it.
    KJ_EXPECT(runCount == 1);
  }

}

KJ_TEST("KJ_DEFER() block syntax") {
  // Test the KJ_DEFER() { ... }; block syntax, which allows statement macros like KJ_IF_SOME
  // inside the deferred code without triggering -Wdangling-else warnings.
  uint i = 0;

  {
    KJ_DEFER() { ++i; };
    KJ_EXPECT(i == 0);
  }
  KJ_EXPECT(i == 1);

  // Test that KJ_IF_SOME works inside KJ_DEFER() without warnings.
  Maybe<int> maybeVal = 42;
  int captured = 0;
  {
    KJ_DEFER() {
      KJ_IF_SOME(val, maybeVal) {
        captured = val;
      }
    };
    KJ_EXPECT(captured == 0);
  }
  KJ_EXPECT(captured == 42);
}

KJ_TEST("kj::ArrayPtr startsWith / endsWith / findFirst / findLast") {
  // Note: char-/byte- optimized versions are covered by string-test.c++.

  int rawArray[] = {12, 34, 56, 34, 12};
  ArrayPtr<int> arr(rawArray);

  KJ_EXPECT(arr.startsWith({12, 34}));
  KJ_EXPECT(arr.startsWith({12, 34, 56}));
  KJ_EXPECT(!arr.startsWith({12, 34, 56, 78}));
  KJ_EXPECT(arr.startsWith({12, 34, 56, 34, 12}));
  KJ_EXPECT(!arr.startsWith({12, 34, 56, 34, 12, 12}));

  KJ_EXPECT(arr.endsWith({34, 12}));
  KJ_EXPECT(arr.endsWith({56, 34, 12}));
  KJ_EXPECT(!arr.endsWith({78, 56, 34, 12}));
  KJ_EXPECT(arr.endsWith({12, 34, 56, 34, 12}));
  KJ_EXPECT(!arr.endsWith({12, 12, 34, 56, 34, 12}));

  KJ_EXPECT(arr.findFirst(12).orDefault(100) == 0);
  KJ_EXPECT(arr.findFirst(34).orDefault(100) == 1);
  KJ_EXPECT(arr.findFirst(56).orDefault(100) == 2);
  KJ_EXPECT(arr.findFirst(78).orDefault(100) == 100);

  KJ_EXPECT(arr.findLast(12).orDefault(100) == 4);
  KJ_EXPECT(arr.findLast(34).orDefault(100) == 3);
  KJ_EXPECT(arr.findLast(56).orDefault(100) == 2);
  KJ_EXPECT(arr.findLast(78).orDefault(100) == 100);
}

KJ_TEST("kj::ArrayPtr fill") {
  int64_t int64Array[] = {12, 34, 56, 34, 12};
  arrayPtr(int64Array).fill(42);
  for (auto i: int64Array) {
    KJ_EXPECT(i == 42);
  }

  // test small sizes separately, since compilers do a memset optimization
  byte byteArray[256]{};
  arrayPtr(byteArray).fill(42);
  for (auto b: byteArray) {
    KJ_EXPECT(b == 42);
  }

  // test an object
  struct SomeObject {
    int64_t i;
    double d;
  };
  SomeObject objs[256];
  arrayPtr(objs).fill(SomeObject{42, 3.1415926});
  for (auto& o: objs) {
    KJ_EXPECT(o.i == 42);
    KJ_EXPECT(o.d == 3.1415926);
  }

  // test filling from an Array
  byte byteArray2[10]{};
  auto source = "abc"_kjb;
  arrayPtr(byteArray2).fill(source);
  KJ_EXPECT("abcabcabca"_kjb == byteArray2);
}

struct Std {};

template<typename T>
static std::span<T> asImpl(Std*, ArrayPtr<T>& arr) {
  return std::span<T>(arr.begin(), arr.size());
}

KJ_TEST("ArrayPtr::as<Std>") {
  int rawArray[] = {12, 34, 56, 34, 12};
  ArrayPtr<int> arr(rawArray);
  std::span<int> stdPtr = arr.as<Std>();
  KJ_EXPECT(stdPtr.size() == 5);
}

KJ_TEST("ArrayPtr::copyFrom") {
  int arr1[] = {12, 34, 56, 34, 12};
  int arr2[] = {98, 67, 9, 22, 107};
  int arr3[] = {98, 67, 9, 22, 107};

  KJ_EXPECT(arrayPtr(arr1) != arrayPtr(arr2));
  KJ_EXPECT(arrayPtr(arr2) == arrayPtr(arr3));

  arrayPtr(arr1).copyFrom(arr2);
  KJ_EXPECT(arrayPtr(arr1) == arrayPtr(arr2));
  KJ_EXPECT(arrayPtr(arr2) == arrayPtr(arr3));
}

// Verifies the expected values of kj::isDisallowedInCoroutine<T>

struct DisallowedInCoroutineStruct {
  KJ_DISALLOW_AS_COROUTINE_PARAM;
};
class DisallowedInCoroutinePublic {
public:
  KJ_DISALLOW_AS_COROUTINE_PARAM;
};
class DisallowedInCoroutinePrivate {
private:
  KJ_DISALLOW_AS_COROUTINE_PARAM;
};
struct AllowedInCoroutine {};

static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutineStruct>());
static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutineStruct&>());
static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutineStruct*>());
static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutinePublic>());
static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutinePublic&>());
static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutinePublic*>());
static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutinePrivate>());
static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutinePrivate&>());
static_assert(_::isDisallowedInCoroutine<DisallowedInCoroutinePrivate*>());
static_assert(!_::isDisallowedInCoroutine<AllowedInCoroutine>());
static_assert(!_::isDisallowedInCoroutine<AllowedInCoroutine&>());
static_assert(!_::isDisallowedInCoroutine<AllowedInCoroutine*>());

KJ_TEST("_kjb") {
  static_assert(isSameType<decltype("abc"_kjb), StaticArrayPtr<const byte>>());
  static_assert(canConvert<StaticArrayPtr<const byte>, ArrayPtr<const byte>>());
  constexpr auto staticBytes = "abc"_kjb;
  static_assert(isSameType<decltype(staticBytes.first(2)), StaticArrayPtr<const byte>>());
  constexpr auto suffix = staticBytes.slice(1);
  static_assert(suffix[0] == 'b');
  static_assert(staticBytes.asBytes().size() == 3);
  auto clonedBytes = staticBytes.clone();
  static_assert(isSameType<decltype(clonedBytes), Array<byte>>());
  KJ_EXPECT(clonedBytes.asPtr() == staticBytes);
  KJ_EXPECT(clonedBytes.begin() != staticBytes.begin());
  {
    ArrayPtr<const byte> arr = "abc"_kjb;
    KJ_EXPECT(arr.size() == 3);
    KJ_EXPECT(arr[0] == 'a');
    KJ_EXPECT(arr[1] == 'b');
    KJ_EXPECT(arr[2] == 'c');
    KJ_EXPECT(arr == "abc"_kjb);
  }

  {
      // _kjb literals can be constexpr too
    constexpr ArrayPtr<const byte> arr2 = "def"_kjb;
    KJ_EXPECT(arr2.size() == 3);
    KJ_EXPECT(arr2[0] == 'd');
    KJ_EXPECT(arr2[1] == 'e');
    KJ_EXPECT(arr2[2] == 'f');
    KJ_EXPECT(arr2 == "def"_kjb);
  }

  // empty array
  KJ_EXPECT(""_kjb.size() == 0);
  KJ_EXPECT(""_kjb == nullptr);
}

KJ_TEST("arrayPtr()") {
  // arrayPtr can be used to create ArrayPtr from a fixed-size array without spelling out types
  byte buffer[1024]{};
  auto ptr = arrayPtr(buffer);
  KJ_EXPECT(ptr.size() == 1024);
}

KJ_TEST("single item arrayPtr()") {
  byte b = 42;
  KJ_EXPECT(arrayPtr(b).size() == 1);
  KJ_EXPECT(arrayPtr(b).begin() == &b);

  // test an object
  struct SomeObject {
    int64_t i;
    double d;
  };
  SomeObject obj = {42, 3.1415};
  kj::asBytes(obj).fill(0);
  KJ_EXPECT(obj.i == 0);
  KJ_EXPECT(obj.d == 0);
}

KJ_TEST("memzero<T>()") {
  // memzero() works for primitive types
  int64_t x = 42;
  memzero(x);
  KJ_EXPECT(x == 0);

  // memzero() works for trivially constructible types
  struct ZeroTest {
    int64_t x;
    double pi;
  };
  ZeroTest t1;

  memzero(t1);
  KJ_EXPECT(t1.x == 0);
  KJ_EXPECT(t1.pi == 0.0);

  // memzero works on statically-sized arrays
  ZeroTest arr[256];
  kj::asBytes(arr).fill(0xff);
  memzero(arr);
  for (auto& t: arr) {
    KJ_EXPECT(t.pi == 0);
  }
}

KJ_NOINLINE void dirtyStack() {
  // Leaves non-zero garbage in the stack area that the next call will use.
  volatile byte junk[4096]{};
  for (auto& b: junk) b = 0xff;
}

struct ImplicitlyConstructed {
  // Has a non-trivial but implicit default constructor, so value-initialization zeroes `value`
  // while default-initialization would leave it uninitialized.
  uint64_t value;
  String str;
};

KJ_NOINLINE bool stackArrayIsValueInitialized(size_t size) {
  KJ_STACK_ARRAY(uint64_t, ints, size, 16, 16);
  KJ_STACK_ARRAY(ImplicitlyConstructed, structs, size, 16, 16);
  KJ_STACK_ARRAY(StringPtr, strs, size, 16, 16);
  KJ_EXPECT(ints.size() == size);
  KJ_EXPECT(structs.size() == size);
  KJ_EXPECT(strs.size() == size);
  for (auto i: kj::indices(ints)) {
    if (ints[i] != 0 || structs[i].value != 0 || structs[i].str != nullptr || strs[i] != "") {
      return false;
    }
  }
  return true;
}

KJ_TEST("KJ_STACK_ARRAY value-initializes elements") {
  // Both on the stack (size <= 16) and on the heap (size > 16).
  for (size_t size: {0, 1, 16, 17, 1000}) {
    dirtyStack();
    KJ_EXPECT(stackArrayIsValueInitialized(size), size);
  }
}

KJ_TEST("KJ_STACK_ARRAY_UNINITIALIZED") {
  for (size_t size: {0, 1, 4, 5, 100}) {
    // NOLINTNEXTLINE(custom-uninitialized-array): testing the macro; written before being read.
    KJ_STACK_ARRAY_UNINITIALIZED(uint, ints, size, 4, 4);
    KJ_EXPECT(ints.size() == size);
    for (auto i: kj::indices(ints)) {
      ints[i] = i;
    }
    for (auto i: kj::indices(ints)) {
      KJ_EXPECT(ints[i] == i);
    }

    // Elements with non-trivial default constructors are still constructed.
    // NOLINTNEXTLINE(custom-uninitialized-array): testing the macro; elements are constructed.
    KJ_STACK_ARRAY_UNINITIALIZED(Maybe<int>, maybes, size, 4, 4);
    for (auto& item: maybes) {
      KJ_EXPECT(item == kj::none);
    }
  }
}

KJ_TEST("ThreadId") {
  auto id1 = ThreadId::current();
  id1.assertCurrentThread();

  auto id2 = ThreadId::current();
  KJ_ASSERT(id2 == id1);

  Thread thread([&]() {
    auto id3 = ThreadId::current();
    id3.assertCurrentThread();
    KJ_ASSERT(id1 != id3);
    KJ_ASSERT(id2 != id3);

    KJ_EXPECT_THROW_MESSAGE("expected id == &currentThreadId", id1.assertCurrentThread());
  });
}

class ExplicitCopy {
public:
  ExplicitCopy() {}
  explicit ExplicitCopy(const ExplicitCopy& other) = default;
  ExplicitCopy(ExplicitCopy&& other) = delete;
};

KJ_TEST("kj::cp() invokes explicit constructor") {
  {
    // non-const copy
    ExplicitCopy a;
    auto aCopy = kj::cp(a);
    (void)aCopy;
  }

  {
    // const copy
    const ExplicitCopy a;
    auto aCopy = kj::cp(a);
    (void)aCopy;
  }
}

class ImplicitCopy {
public:
  ImplicitCopy() {}
  ImplicitCopy(const ImplicitCopy& other) = default;
  ImplicitCopy(ImplicitCopy&& other) = delete;
};

KJ_TEST("kj::cp() invokes implicit constructor") {
  {
    // non-const copy
    ImplicitCopy a;
    auto aCopy = kj::cp(a);
    (void)aCopy;
  }

  {
    // const copy
    const ImplicitCopy a;
    auto aCopy = kj::cp(a);
    (void)aCopy;
  }
}

KJ_TEST("KJ_IREQUIRE failure") {
  auto check = [](auto&& func, int line, kj::StringPtr description) {
    KJ_IF_SOME(e, kj::runCatchingExceptions(func)) {
      KJ_EXPECT(e.getType() == kj::Exception::Type::FAILED);
      // Not "kj/common-test.c++": MSVC's __FILE__ uses backslashes.
      KJ_EXPECT(kj::StringPtr(e.getFile()).endsWith("common-test.c++"), e.getFile());
      KJ_EXPECT(e.getLine() == line, e.getLine(), line);
      KJ_EXPECT(e.getDescription() == description, e.getDescription(), description);
    } else {
      KJ_FAIL_EXPECT("didn't throw", line);
    }
  };

  size_t a = 1, b = 2, c = 3;
  bool no = false;
  check([&]() { KJ_IREQUIRE(no); }, __LINE__, "expected no");
  check([&]() { KJ_IREQUIRE(a == 2, "a must be two"); }, __LINE__,
        "expected a == 2; a must be two");
  check([&]() { KJ_IREQUIRE(a > b, "out of order", a); }, __LINE__,
        "expected a > b; out of order; a = 1");
  check([&]() { KJ_IREQUIRE(a > b, "out of order", a, b); }, __LINE__,
        "expected a > b; out of order; a = 1; b = 2");
  check([&]() { KJ_IREQUIRE(a + b != c, "sum", a, b, c); }, __LINE__,
        "expected a + b != c; sum; a = 1; b = 2; c = 3");
  check([&]() { KJ_IREQUIRE(strcmp("a\"b", "c") == 0, "quoted \"x\""); }, __LINE__,
        "expected strcmp(\"a\\\"b\", \"c\") == 0; quoted \"x\"");
}

}  // namespace
}  // namespace kj
