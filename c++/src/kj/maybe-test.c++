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
#include "array.h"
#include "memory.h"
#include "string.h"
#include "test.h"
#include <stdexcept>

namespace kj {
namespace {

struct ImplicitToInt {
  int i;

  operator int() const {
    return i;
  }
};

struct MutableToInt {
  int value;
  operator int() & { return value; }
};

struct RefQualifiedToInt {
  operator int() & { return 123; }
  operator int() const & { return 456; }
  operator int() && { return 789; }
};

static_assert(canConvert<Maybe<int>, Maybe<long>>());
static_assert(canConvert<Maybe<ImplicitToInt>, Maybe<int>>());
static_assert(canConvert<Maybe<MutableToInt>&, Maybe<int>>());
static_assert(!canConvert<const Maybe<MutableToInt>&, Maybe<int>>());
static_assert(!canConvert<Maybe<MutableToInt>, Maybe<int>>());
static_assert(canConvert<Maybe<MutableToInt&>, Maybe<int>>());
static_assert(canConvert<Maybe<Array<int>>&, Maybe<ArrayPtr<int>>>());
static_assert(!canConvert<const Maybe<Array<int>>&, Maybe<ArrayPtr<int>>>());
static_assert(canConvert<const Maybe<Array<int>>&, Maybe<ArrayPtr<const int>>>());
static_assert(canConvert<const Maybe<String>&, Maybe<StringPtr>>());
static_assert(!canConvert<Maybe<int>, Maybe<String>>());
static_assert(!_::ConstructibleFrom<Maybe<String>, Maybe<int>>);
static_assert(_::AssignableFrom<Maybe<int>, Maybe<MutableToInt>&>);
static_assert(!_::AssignableFrom<Maybe<int>, const Maybe<MutableToInt>&>);
static_assert(!_::AssignableFrom<Maybe<String>, Maybe<int>>);
static_assert(_::AssignableFrom<Maybe<long>, Maybe<int>>);
static_assert(_::AssignableFrom<Maybe<long>, const Maybe<int>&>);
static_assert(_::AssignableFrom<Maybe<long>, Maybe<int&>>);

struct CopyingStringOwner {
  operator String() const;
};
struct ExplicitViewOwner {
  explicit operator ArrayPtr<const int>() const noexcept;
};
struct ThrowingExplicitViewOwner {
  explicit operator ArrayPtr<const int>() &&;
};

// Direct-initializing a StringPtr from CopyingStringOwner constructs it from a temporary String,
// so the contained pointer would refer to a destroyed object.
static_assert(!_::ConstructibleFrom<Maybe<StringPtr>, Maybe<CopyingStringOwner>&>);
static_assert(!_::ConstructibleFrom<Maybe<StringPtr>, const Maybe<CopyingStringOwner>&>);
static_assert(!_::ConstructibleFrom<Maybe<StringPtr>, Maybe<CopyingStringOwner>>);
static_assert(!_::ConstructibleFrom<Maybe<StringPtr>, Maybe<CopyingStringOwner&>>);
// Explicit conversion operators that return the pointer type remain available, and noexcept
// follows the conversion that is actually performed.
static_assert(_::ConstructibleFrom<Maybe<ArrayPtr<const int>>, Maybe<ExplicitViewOwner>&>);
static_assert(!canConvert<Maybe<ExplicitViewOwner>&, Maybe<ArrayPtr<const int>>>());
static_assert(_::NoThrowConstructibleFrom<
    Maybe<ArrayPtr<const int>>, Maybe<ExplicitViewOwner>>);
static_assert(_::NoThrowConstructibleFrom<
    Maybe<ArrayPtr<const int>>, Maybe<ArrayPtr<int>>>);
static_assert(!_::NoThrowConstructibleFrom<
    Maybe<ArrayPtr<const int>>, Maybe<ThrowingExplicitViewOwner>>);

struct Immovable {
  Immovable() = default;
  KJ_DISALLOW_COPY_AND_MOVE(Immovable);
};

struct CopyOrMove {
  // Type that detects the difference between copy and move.
  CopyOrMove(int i): i(i) {}
  CopyOrMove(CopyOrMove&& other): i(other.i) { other.i = -1; }
  CopyOrMove(const CopyOrMove&) = default;

  int i;
};

struct CloneableMaybeValue {
  int clone() const { return 123; }
};

struct NonConstCloneableMaybeValue {
  int clone() { return 123; }
};

struct NonCloneableMaybeValue {};

static_assert(Cloneable<Maybe<CloneableMaybeValue>>);
static_assert(Cloneable<const Maybe<CloneableMaybeValue>>);
static_assert(Cloneable<Maybe<CloneableMaybeValue&>>);
static_assert(Cloneable<const Maybe<CloneableMaybeValue&>>);
static_assert(Cloneable<Maybe<NonConstCloneableMaybeValue>>);
static_assert(!Cloneable<const Maybe<NonConstCloneableMaybeValue>>);
static_assert(Cloneable<Maybe<NonConstCloneableMaybeValue&>>);
static_assert(!Cloneable<const Maybe<NonConstCloneableMaybeValue&>>);
static_assert(!Cloneable<Maybe<NonCloneableMaybeValue>>);
static_assert(!Cloneable<Maybe<NonCloneableMaybeValue&>>);

// =======================================================================================

// Test types for converting constructor tests

struct Base {
  int value;
  explicit Base(int v): value(v) {}
  virtual ~Base() = default;
};

struct Derived: Base {
  explicit Derived(int v): Base(v) {}
};

// Niche optimization test types

struct MoveOnlyNiche {
  // A move-only type where value == 0 represents the "none" niche state.
  int value;

  explicit MoveOnlyNiche(int v): value(v) {}
  MoveOnlyNiche(MoveOnlyNiche&& other): value(other.value) { other.value = 0; }
  MoveOnlyNiche& operator=(MoveOnlyNiche&& other) {
    value = other.value;
    other.value = 0;
    return *this;
  }
  KJ_DISALLOW_COPY(MoveOnlyNiche);

  friend struct ::kj::MaybeTraits<MoveOnlyNiche>;
};

struct NonMoveableNiche {
  // A non-moveable type where value == 0 represents the "none" niche state.
  int value;

  explicit NonMoveableNiche(int v): value(v) {}
  KJ_DISALLOW_COPY_AND_MOVE(NonMoveableNiche);

  friend struct ::kj::MaybeTraits<NonMoveableNiche>;
};

struct NicheInt {
  // A niche-optimized int wrapper. Uses -1 as none (so 0 is a valid value).
  // Has implicit copy/move that doesn't change the source (just copies the int).
  int value;

  NicheInt(int v): value(v) {}
  operator int() const { return value; }

  friend struct ::kj::MaybeTraits<NicheInt>;
};

struct NonNicheInt {
  // A non-niche-optimized int wrapper.
  // No MaybeTraits, so Maybe<NonNicheInt> uses the regular isSet-based NullableValue.
  int value;

  NonNicheInt(int v): value(v) {}
  operator int() const { return value; }
};

struct NoneThrowingNiche {
  // A niche-optimized type that throws if move/copy constructed from its none state.
  // This verifies that NullableValue never tries to construct from a none value.
  int value;

  explicit NoneThrowingNiche(int v): value(v) {}

  NoneThrowingNiche(NoneThrowingNiche&& other): value(other.value) {
    if (other.value == 0) {
      throw std::logic_error("moved from none!");
    }
    other.value = -1;  // moved-from state, NOT none
  }

  NoneThrowingNiche(const NoneThrowingNiche& other): value(other.value) {
    if (other.value == 0) {
      throw std::logic_error("copied from none!");
    }
  }

  NoneThrowingNiche& operator=(NoneThrowingNiche&& other) {
    if (other.value == 0) {
      throw std::logic_error("move-assigned from none!");
    }
    value = other.value;
    other.value = -1;  // moved-from state, NOT none
    return *this;
  }

  NoneThrowingNiche& operator=(const NoneThrowingNiche& other) {
    if (other.value == 0) {
      throw std::logic_error("copy-assigned from none!");
    }
    value = other.value;
    return *this;
  }

  friend struct ::kj::MaybeTraits<NoneThrowingNiche>;
};

struct NoneDestructorCounter {
  // A niche-optimized type that counts destructor calls and asserts its destructor is never
  // called with the none value. This verifies that Maybe never destroys none values.
  int value;

  static int nonNoneDestroyCount;
  static int noneDestroyCount;  // Should always remain 0

  explicit NoneDestructorCounter(int v): value(v) {}

  NoneDestructorCounter(NoneDestructorCounter&& other): value(other.value) {
    other.value = -1;  // moved-from state, NOT none (which is 0)
  }

  NoneDestructorCounter& operator=(NoneDestructorCounter&& other) {
    value = other.value;
    other.value = -1;  // moved-from state, NOT none
    return *this;
  }

  ~NoneDestructorCounter() {
    if (value == 0) {
      ++noneDestroyCount;  // This should never happen!
    } else {
      ++nonNoneDestroyCount;
    }
  }

  KJ_DISALLOW_COPY(NoneDestructorCounter);

  friend struct ::kj::MaybeTraits<NoneDestructorCounter>;
};

int NoneDestructorCounter::nonNoneDestroyCount = 0;
int NoneDestructorCounter::noneDestroyCount = 0;

struct MoveCountNiche {
  // A niche-optimized type that counts move constructor calls, distinguishing whether the
  // source was in the none state (value == 0). Used to test noneIsMoveSafe behavior.
  int value;

  static int moveFromNoneCount;
  static int moveFromValueCount;

  static void resetCounts() {
    moveFromNoneCount = 0;
    moveFromValueCount = 0;
  }

  explicit MoveCountNiche(int v): value(v) {}

  MoveCountNiche(MoveCountNiche&& other): value(other.value) {
    if (other.value == 0) {
      ++moveFromNoneCount;
    } else {
      ++moveFromValueCount;
    }
    other.value = 0;  // moved-from state IS the none state
  }

  MoveCountNiche& operator=(MoveCountNiche&& other) {
    value = other.value;
    other.value = 0;
    return *this;
  }

  KJ_DISALLOW_COPY(MoveCountNiche);

  friend struct ::kj::MaybeTraits<MoveCountNiche>;
};

int MoveCountNiche::moveFromNoneCount = 0;
int MoveCountNiche::moveFromValueCount = 0;

}  // namespace

// MaybeTraits specializations for test types
template <>
struct MaybeTraits<MoveOnlyNiche> {
  // Niche optimization: value == 0 is the "none" state
  static void initNone(MoveOnlyNiche* ptr) noexcept { kj::ctor(*ptr, 0); }
  static bool isNone(const MoveOnlyNiche& m) noexcept { return m.value == 0; }
  static constexpr bool noneIsMoveSafe = true;
};

template <>
struct MaybeTraits<NonMoveableNiche> {
  // Niche optimization: value == 0 is the "none" state
  static void initNone(NonMoveableNiche* ptr) noexcept { kj::ctor(*ptr, 0); }
  static bool isNone(const NonMoveableNiche& m) noexcept { return m.value == 0; }
  static constexpr bool noneIsMoveSafe = false;
};

template <>
struct MaybeTraits<NicheInt> {
  // Niche optimization: value == -1 is the "none" state
  static void initNone(NicheInt* ptr) noexcept { kj::ctor(*ptr, -1); }
  static bool isNone(const NicheInt& m) noexcept { return m.value == -1; }
  static constexpr bool noneIsMoveSafe = true;
};

template <>
struct MaybeTraits<NoneThrowingNiche> {
  // Niche optimization: value == 0 is the "none" state
  static void initNone(NoneThrowingNiche* ptr) noexcept { kj::ctor(*ptr, 0); }
  static bool isNone(const NoneThrowingNiche& m) noexcept { return m.value == 0; }
  static constexpr bool noneIsMoveSafe = false;
};

template <>
struct MaybeTraits<NoneDestructorCounter> {
  // Niche optimization: value == 0 is the "none" state
  static void initNone(NoneDestructorCounter* ptr) noexcept { kj::ctor(*ptr, 0); }
  static bool isNone(const NoneDestructorCounter& m) noexcept { return m.value == 0; }
  static constexpr bool noneIsMoveSafe = false;
};

template <>
struct MaybeTraits<MoveCountNiche> {
  // Niche optimization: value == 0 is the "none" state
  static void initNone(MoveCountNiche* ptr) noexcept { kj::ctor(*ptr, 0); }
  static bool isNone(const MoveCountNiche& m) noexcept { return m.value == 0; }
  // noneIsMoveSafe = true: NullableValue will unconditionally call T's move ctor,
  // even when source is in the none state.
  static constexpr bool noneIsMoveSafe = true;
};

namespace {

// =======================================================================================
// Test wrapper for dereferencingConversion functionality (standalone, doesn't depend on memory.h)

// A simple smart pointer type for testing Maybe<T> -> Maybe<U&> conversion
template <typename T>
class TestPtr {
public:
  TestPtr(): ptr(nullptr) {}
  explicit TestPtr(T* p): ptr(p) {}
  ~TestPtr() { delete ptr; }

  TestPtr(TestPtr&& other): ptr(other.ptr) { other.ptr = nullptr; }
  TestPtr& operator=(TestPtr&& other) {
    if (this != &other) {
      delete ptr;
      ptr = other.ptr;
      other.ptr = nullptr;
    }
    return *this;
  }

  // Converting constructor: TestPtr<U> -> TestPtr<T> when U* converts to T*
  // This mimics Own<T>'s behavior of allowing Own<Derived> -> Own<Base>.
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  TestPtr(TestPtr<U>&& other): ptr(other.ptr) { other.ptr = nullptr; }

  // Converting assignment: TestPtr<U> -> TestPtr<T> when U* converts to T*.
  // Own<T> doesn't have this, but we add it here to test Maybe's delegation path for
  // operator=(U&&) when T has a converting assignment operator.
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  TestPtr& operator=(TestPtr<U>&& other) {
    T* old = ptr;
    ptr = other.ptr;
    other.ptr = nullptr;
    delete old;
    return *this;
  }

  KJ_DISALLOW_COPY(TestPtr);

  T* get() const { return ptr; }
  T& operator*() const { return *ptr; }
  T* operator->() const { return ptr; }

private:
  T* ptr;

  template <typename U>
  friend class TestPtr;
  friend struct ::kj::MaybeTraits<TestPtr<T>>;
};

template <typename T>
TestPtr<T> makeTestPtr(T* p) { return TestPtr<T>(p); }

}  // namespace (anonymous)

// MaybeTraits for TestPtr - enables niche optimization, converting constructor, and deref conversion
template <typename T>
struct MaybeTraits<TestPtr<T>> {
  // Niche optimization: nullptr is the "none" state
  static void initNone(TestPtr<T>* ptr) noexcept { kj::ctor(*ptr); }
  static bool isNone(const TestPtr<T>& p) noexcept { return p.get() == nullptr; }

  // Allow implicit conversions (use T's implicit conversions)
  static constexpr bool convertingConstructor = true;

  // Reference conversion: Maybe<TestPtr<T>> -> Maybe<T&> via dereference
  static constexpr bool dereferencingConversion = true;

  static constexpr bool noneIsMoveSafe = true;
};

namespace {

KJ_TEST("Maybe") {
  {
    Maybe<int> m = 123;
    KJ_EXPECT(!(m == kj::none));
    KJ_EXPECT(m != kj::none);
    KJ_IF_SOME(v, m) {
      KJ_EXPECT(123 == v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_EXPECT(123 == v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    // NullableValue's move constructor clears the source, so m is now none.
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(456 == m.orDefault(456));
    bool ranLazy = false;
    KJ_EXPECT(456 == m.orDefault([&] {
      ranLazy = true;
      return 456;
    }));
    KJ_EXPECT(ranLazy);

    // Re-set m to test orDefault with a value present.
    m = 123;
    KJ_IF_SOME(v, m) {
      int notUsedForRef = 5;
      const int& ref = m.orDefault([&]() -> int& { return notUsedForRef; });

      KJ_EXPECT(ref == v);
      KJ_EXPECT(&ref == &v);

      const int& ref2 = m.orDefault([notUsed = 5]() -> int { return notUsed; });
      KJ_EXPECT(&ref != &ref2);
      KJ_EXPECT(ref2 == 123);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
  }

  {
    Maybe<Own<CopyOrMove>> m = kj::heap<CopyOrMove>(123);
    KJ_EXPECT(!(m == kj::none));
    KJ_EXPECT(m != kj::none);
    KJ_IF_SOME(v, m) {
      KJ_EXPECT(123 == v->i);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_EXPECT(123 == v->i);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    // We have moved the kj::Own away, so this should give us the default and leave the Maybe empty.
    KJ_EXPECT(456 == m.orDefault(heap<CopyOrMove>(456))->i);
    KJ_EXPECT(m == kj::none);

    bool ranLazy = false;
    KJ_EXPECT(123 == mv(m).orDefault([&] {
      ranLazy = true;
      return heap<CopyOrMove>(123);
    })->i);
    KJ_EXPECT(ranLazy);
    KJ_EXPECT(m == kj::none);

    m = heap<CopyOrMove>(123);
    KJ_EXPECT(m != kj::none);
    ranLazy = false;
    KJ_EXPECT(123 == mv(m).orDefault([&] {
      ranLazy = true;
      return heap<CopyOrMove>(456);
    })->i);
    KJ_EXPECT(!ranLazy);
    KJ_EXPECT(m == kj::none);
  }

  {
    Maybe<int> empty;
    int defaultValue = 5;
    auto& ref1 = empty.orDefault([&defaultValue]() -> int& {
      return defaultValue;
    });
    KJ_EXPECT(&ref1 == &defaultValue);

    auto ref2 = empty.orDefault([&]() -> int { return defaultValue; });
    KJ_EXPECT(&ref2 != &defaultValue);
  }

  {
    Maybe<int> m = 0;
    KJ_EXPECT(!(m == kj::none));
    KJ_EXPECT(m != kj::none);
    KJ_IF_SOME(v, m) {
      KJ_EXPECT(0 == v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_EXPECT(0 == v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    // NullableValue's move constructor clears the source, so m is now none.
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(456 == m.orDefault(456));
    bool ranLazy = false;
    KJ_EXPECT(456 == m.orDefault([&] {
      ranLazy = true;
      return 456;
    }));
    KJ_EXPECT(ranLazy);
  }

  {
    Maybe<int> m = kj::none;
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(!(m != kj::none));
    KJ_IF_SOME(v, m) {
      KJ_FAIL_EXPECT("unexpected");
      KJ_EXPECT(0 == v);  // avoid unused warning
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_FAIL_EXPECT("unexpected");
      KJ_EXPECT(0 == v);  // avoid unused warning
    }
    KJ_EXPECT(456 == m.orDefault(456));
    bool ranLazy = false;
    KJ_EXPECT(456 == m.orDefault([&] {
      ranLazy = true;
      return 456;
    }));
    KJ_EXPECT(ranLazy);
  }

  int i = 234;
  {
    Maybe<int&> m = i;
    KJ_EXPECT(!(m == kj::none));
    KJ_EXPECT(m != kj::none);
    KJ_IF_SOME(v, m) {
      KJ_EXPECT(&i == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_EXPECT(&i == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_EXPECT(234 == m.orDefault(456));
  }

  {
    Maybe<int&> m = kj::none;
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(!(m != kj::none));
    KJ_IF_SOME(v, m) {
      KJ_FAIL_EXPECT("unexpected");
      KJ_EXPECT(0 == v);  // avoid unused warning
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_FAIL_EXPECT("unexpected");
      KJ_EXPECT(0 == v);  // avoid unused warning
    }
    KJ_EXPECT(456 == m.orDefault(456));
  }

  {
    Maybe<int&> m = &i;
    KJ_EXPECT(!(m == kj::none));
    KJ_EXPECT(m != kj::none);
    KJ_IF_SOME(v, m) {
      KJ_EXPECT(&i == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_EXPECT(&i == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_EXPECT(234 == m.orDefault(456));
  }

  {
    const Maybe<int&> m2 = &i;
    Maybe<const int&> m = m2;
    KJ_EXPECT(!(m == kj::none));
    KJ_EXPECT(m != kj::none);
    KJ_IF_SOME(v, m) {
      KJ_EXPECT(&i == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_EXPECT(&i == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_EXPECT(234 == m.orDefault(456));
  }

  {
    Maybe<int&> m = implicitCast<int*>(nullptr);
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(!(m != kj::none));
    KJ_IF_SOME(v, m) {
      KJ_FAIL_EXPECT("unexpected");
      KJ_EXPECT(0 == v);  // avoid unused warning
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_FAIL_EXPECT("unexpected");
      KJ_EXPECT(0 == v);  // avoid unused warning
    }
    KJ_EXPECT(456 == m.orDefault(456));
  }

  {
    Maybe<int> mi = i;
    Maybe<int&> m = mi;
    KJ_EXPECT(!(m == kj::none));
    KJ_EXPECT(m != kj::none);
    KJ_IF_SOME(v, m) {
      KJ_EXPECT(&KJ_ASSERT_NONNULL(mi) == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_EXPECT(&KJ_ASSERT_NONNULL(mi) == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_EXPECT(234 == m.orDefault(456));
  }

  {
    Maybe<int> mi = kj::none;
    Maybe<int&> m = mi;
    KJ_EXPECT(m == kj::none);
    KJ_IF_SOME(v, m) {
      KJ_FAIL_EXPECT(v);
    }
  }

  {
    const Maybe<int> mi = i;
    Maybe<const int&> m = mi;
    KJ_EXPECT(!(m == kj::none));
    KJ_EXPECT(m != kj::none);
    KJ_IF_SOME(v, m) {
      KJ_EXPECT(&KJ_ASSERT_NONNULL(mi) == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, mv(m)) {
      KJ_EXPECT(&KJ_ASSERT_NONNULL(mi) == &v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_EXPECT(234 == m.orDefault(456));
  }

  {
    const Maybe<int> mi = kj::none;
    Maybe<const int&> m = mi;
    KJ_EXPECT(m == kj::none);
    KJ_IF_SOME(v, m) {
      KJ_FAIL_EXPECT(v);
    }
  }

  {
    // Verify orDefault() works with move-only types.
    Maybe<kj::String> m = kj::none;
    kj::String s = kj::mv(m).orDefault(kj::str("foo"));
    KJ_EXPECT("foo" == s);
    KJ_EXPECT("foo" == kj::mv(m).orDefault([] {
      return kj::str("foo");
    }));
  }

  {
    // Test a case where an implicit conversion didn't used to happen correctly.
    Maybe<ImplicitToInt> m(ImplicitToInt { 123 });
    Maybe<uint> m2(m);
    Maybe<uint> m3(kj::mv(m));
    KJ_IF_SOME(v, m2) {
      KJ_EXPECT(123 == v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
    KJ_IF_SOME(v, m3) {
      KJ_EXPECT(123 == v);
    } else {
      KJ_FAIL_EXPECT("unexpected");
    }
  }

  {
    // Test usage of immovable types.
    Maybe<Immovable> m;
    KJ_EXPECT(m == kj::none);
    m.emplace();
    KJ_EXPECT(m != kj::none);
    m = kj::none;
    KJ_EXPECT(m == kj::none);
  }

  {
    // Test that initializing Maybe<T> from Maybe<T&>&& does a copy, not a move.
    CopyOrMove x(123);
    Maybe<CopyOrMove&> m(x);
    Maybe<CopyOrMove> m2 = kj::mv(m);
    KJ_EXPECT(m == kj::none);  // m is moved out of and cleared
    KJ_EXPECT(x.i == 123);  // but what m *referenced* was not moved out of
    KJ_EXPECT(KJ_ASSERT_NONNULL(m2).i == 123);  // m2 is a copy of what m referenced
  }

  {
    // Test that a moved-out-of Maybe<T> is left empty after move constructor.
    Maybe<int> m = 123;
    KJ_EXPECT(m != kj::none);

    Maybe<int> n(kj::mv(m));
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(n != kj::none);
  }

  {
    // Test that a moved-out-of Maybe<T> is left empty after move constructor.
    Maybe<int> m = 123;
    KJ_EXPECT(m != kj::none);

    Maybe<int> n = kj::mv(m);
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(n != kj::none);
  }

  {
    // Test that a moved-out-of Maybe<T&> is left empty when moved to a Maybe<T>.
    int x = 123;
    Maybe<int&> m = x;
    KJ_EXPECT(m != kj::none);

    Maybe<int> n(kj::mv(m));
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(n != kj::none);
  }

  {
    // Test that a moved-out-of Maybe<T&> is left empty when moved to another Maybe<T&>.
    int x = 123;
    Maybe<int&> m = x;
    KJ_EXPECT(m != kj::none);

    Maybe<int&> n(kj::mv(m));
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(n != kj::none);
  }

  {
    Maybe<int> m1 = 123;
    Maybe<int> m2 = 123;
    Maybe<int> m3 = 456;
    Maybe<int> m4 = kj::none;
    Maybe<int> m5 = kj::none;

    KJ_EXPECT(m1 == m2);
    KJ_EXPECT(m1 != m3);
    KJ_EXPECT(m1 != m4);
    KJ_EXPECT(m4 == m5);
    KJ_EXPECT(m4 != m1);
  }

  {
    Maybe<ConstString> m = ConstString(kj::str("foo"));
    auto cloned = m.clone();
    KJ_EXPECT(cloned != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned).cStr() != KJ_ASSERT_NONNULL(m).cStr());

    Maybe<ConstString> empty = kj::none;
    KJ_EXPECT(empty.clone() == kj::none);
  }

  {
    // cloned value can be of different type
    Maybe<StringPtr> m = StringPtr("foo");
    Maybe<String> cloned = m.clone();
    KJ_EXPECT(cloned != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned) == "foo");
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned).cStr() != KJ_ASSERT_NONNULL(m).begin());
  }

  {
    // references are cloned into values
    StringPtr str = "bar";
    Maybe<StringPtr&> m = str;
    Maybe<String> cloned = m.clone();
    KJ_EXPECT(cloned != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned) == "bar");
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned).cStr() != KJ_ASSERT_NONNULL(m).begin());
  }

  {
    Maybe<String> m = kj::str("baz");
    Maybe<String> cloned = m.clone();
    KJ_EXPECT(cloned != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned) == "baz");
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned).cStr() != KJ_ASSERT_NONNULL(m).cStr());
  }

  {
    // clone is deep
    StringPtr values[] = {"one", "two"};
    Maybe<ArrayPtr<const StringPtr>> m = ArrayPtr<const StringPtr>(values);
    Maybe<Array<String>> cloned = m.clone();
    KJ_EXPECT(cloned != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned).size() == 2);
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned)[0] == "one");
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned)[1] == "two");
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned)[0].begin() != KJ_ASSERT_NONNULL(m)[0].begin());
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned)[1].begin() != KJ_ASSERT_NONNULL(m)[1].begin());
  }

  {
    // clone can change multiple types
    Maybe<Array<const StringPtr>> m = heapArray<const StringPtr>({"three", "four"});
    Maybe<Array<String>> cloned = m.clone();
    KJ_EXPECT(cloned != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned).size() == 2);
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned)[0] == "three");
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned)[1] == "four");
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned)[0].begin() != KJ_ASSERT_NONNULL(m)[0].begin());
    KJ_EXPECT(KJ_ASSERT_NONNULL(cloned)[1].begin() != KJ_ASSERT_NONNULL(m)[1].begin());
  }

  {
    // type deduction in various circumstances
    struct IntWrapper {
      IntWrapper(int i): i(i) {}
      int i;

      static int twice(Maybe<IntWrapper> i) {
        return i.orDefault(0).i * 2;
      }
    };

    // You can't write twice(5), you need to specify some of the types
    KJ_EXPECT(10 == IntWrapper::twice(Maybe<IntWrapper>(5)));
    KJ_EXPECT(10 == IntWrapper::twice(IntWrapper(5)));

    // kj::some solves this problem elegantly
    KJ_EXPECT(10 == IntWrapper::twice(kj::some(5)));
  }
}

KJ_TEST("Maybe assertSome") {
  int value = 123;

  Maybe<int> maybeValue = value;
  KJ_EXPECT(&maybeValue.assertSome() != &value);
  KJ_EXPECT(maybeValue.assertSome() == value);
  maybeValue.assertSome() = 456;
  KJ_EXPECT(KJ_ASSERT_NONNULL(maybeValue) == 456);

  Maybe<int&> maybeReference = value;
  KJ_EXPECT(&maybeReference.assertSome() == &value);
  maybeReference.assertSome() = 789;
  KJ_EXPECT(value == 789);

  const Maybe<int&> constMaybeReference = value;
  KJ_EXPECT(constMaybeReference.assertSome() == value);

  const Maybe<int> constMaybeValue = value;
  static_assert(isSameType<decltype(kj::mv(maybeValue).assertSome()), int>());
  static_assert(isSameType<decltype(kj::mv(constMaybeValue).assertSome()), const int&&>());
  static_assert(isSameType<decltype(kj::mv(maybeReference).assertSome()), int&>());
  static_assert(isSameType<decltype(kj::mv(constMaybeReference).assertSome()), const int&>());

  Maybe<int> movedByAssertNonNull = 123;
  KJ_EXPECT(KJ_ASSERT_NONNULL(kj::mv(movedByAssertNonNull)) == 123);
  movedByAssertNonNull.assertNone();

  Maybe<int> movedByAssertSome = 456;
  KJ_EXPECT(kj::mv(movedByAssertSome).assertSome() == 456);
  movedByAssertSome.assertNone();

  KJ_EXPECT(kj::mv(maybeReference).assertSome() == value);

  Maybe<int> emptyValue = kj::none;
  emptyValue.assertNone();
  Maybe<int&> emptyReference = kj::none;
  emptyReference.assertNone();

  KJ_EXPECT_THROW_MESSAGE("null Maybe<> dereference", (void)emptyValue.assertSome());
  KJ_EXPECT_THROW_MESSAGE("null Maybe<> dereference", (void)emptyReference.assertSome());
  KJ_EXPECT_THROW_MESSAGE("expected Maybe<> to be none", maybeValue.assertNone());
  KJ_EXPECT_THROW_MESSAGE("expected Maybe<> to be none", maybeReference.assertNone());
}

KJ_TEST("Maybe emplaceInit") {
  {
    Maybe<int> m;
    m.emplaceInit(123);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m) == 123);
  }

  {
    // from another maybe
    Maybe<int> src = 456;
    Maybe<int> dst;
    dst.emplaceInit(kj::mv(src));
    KJ_EXPECT(KJ_ASSERT_NONNULL(dst) == 456);
    KJ_EXPECT(src == kj::none);
  }

  {
    // from another maybe
    Maybe<int> src = kj::none;
    Maybe<int> dst;
    dst.emplaceInit(kj::mv(src));
    KJ_EXPECT(dst == kj::none);
    KJ_EXPECT(src == kj::none);
  }
  {
    Maybe<int> m = 1;
    KJ_EXPECT_THROW(FAILED, m.emplaceInit(2));
  }

  {
    Maybe<int> src = 2;
    Maybe<int> dst = 1;
    KJ_EXPECT_THROW(FAILED, dst.emplaceInit(kj::mv(src)));
    KJ_EXPECT(KJ_ASSERT_NONNULL(src) == 2);
    KJ_EXPECT(KJ_ASSERT_NONNULL(dst) == 1);
  }
}

KJ_TEST("Maybe emplaceInit with niche-optimized type") {
  NoneDestructorCounter::noneDestroyCount = 0;
  NoneDestructorCounter::nonNoneDestroyCount = 0;

  {
    Maybe<NoneDestructorCounter> src;
    src.emplaceInit(42);
    KJ_EXPECT(src != kj::none);

    // from another maybe
    Maybe<NoneDestructorCounter> dst;
    dst.emplaceInit(kj::mv(src));
    KJ_EXPECT(src == kj::none);
    KJ_EXPECT(dst != kj::none);
  }

  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);

  {
    Maybe<NoneDestructorCounter> src;
    Maybe<NoneDestructorCounter> dst;
    dst.emplaceInit(kj::mv(src));
    KJ_EXPECT(src == kj::none);
    KJ_EXPECT(dst == kj::none);
  }

  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);
}

KJ_TEST("Maybe constness") {
  int i;

  Maybe<int&> mi = i;
  const Maybe<int&> cmi = mi;
//  const Maybe<int&> cmi2 = cmi;    // shouldn't compile!  Transitive const violation.

  KJ_IF_SOME(i2, cmi) {
    KJ_EXPECT(&i == &i2);
  } else {
    KJ_FAIL_EXPECT("unexpected");
  }

  Maybe<const int&> mci = mi;
  const Maybe<const int&> cmci = mci;
  const Maybe<const int&> cmci2 = cmci;

  KJ_IF_SOME(i2, cmci2) {
    KJ_EXPECT(&i == &i2);
  } else {
    KJ_FAIL_EXPECT("unexpected");
  }
}

#if __GNUC__
KJ_TEST("Maybe unwrap or return") {
  {
    auto func = [](Maybe<int> i) -> int {
      int& j = KJ_UNWRAP_OR_RETURN(i, -1);
      KJ_EXPECT(&j == &KJ_ASSERT_NONNULL(i));
      return j + 2;
    };

    KJ_EXPECT(func(123) == 125);
    KJ_EXPECT(func(kj::none) == -1);
  }

  {
    auto func = [&](Maybe<String> maybe) -> int {
      String str = KJ_UNWRAP_OR_RETURN(kj::mv(maybe), -1);
      return str.parseAs<int>();
    };

    KJ_EXPECT(func(kj::str("123")) == 123);
    KJ_EXPECT(func(kj::none) == -1);
  }

  // Test void return.
  {
    int val = 0;
    auto func = [&](Maybe<int> i) {
      val = KJ_UNWRAP_OR_RETURN(i);
    };

    func(123);
    KJ_EXPECT(val == 123);
    val = 321;
    func(kj::none);
    KJ_EXPECT(val == 321);
  }

  // Test KJ_UNWRAP_OR
  {
    bool wasNull = false;
    auto func = [&](Maybe<int> i) -> int {
      int& j = KJ_UNWRAP_OR(i, {
        wasNull = true;
        return -1;
      });
      KJ_EXPECT(&j == &KJ_ASSERT_NONNULL(i));
      return j + 2;
    };

    KJ_EXPECT(func(123) == 125);
    KJ_EXPECT(!wasNull);
    KJ_EXPECT(func(kj::none) == -1);
    KJ_EXPECT(wasNull);
  }

  {
    bool wasNull = false;
    auto func = [&](Maybe<String> maybe) -> int {
      String str = KJ_UNWRAP_OR(kj::mv(maybe), {
        wasNull = true;
        return -1;
      });
      return str.parseAs<int>();
    };

    KJ_EXPECT(func(kj::str("123")) == 123);
    KJ_EXPECT(!wasNull);
    KJ_EXPECT(func(kj::none) == -1);
    KJ_EXPECT(wasNull);
  }

  // Test void return.
  {
    int val = 0;
    auto func = [&](Maybe<int> i) {
      val = KJ_UNWRAP_OR(i, {
        return;
      });
    };

    func(123);
    KJ_EXPECT(val == 123);
    val = 321;
    func(kj::none);
    KJ_EXPECT(val == 321);
  }

}
#endif

// =======================================================================================
// Maybe<T> converting constructor tests
//
// The convertingConstructor MaybeTraits option exists to solve the "two user-defined conversions"
// problem. In C++, an implicit conversion sequence can only have ONE user-defined conversion.
// Without convertingConstructor=true:
//   Maybe<TestPtr<Base>> m = testPtrDerived;  // FAILS: TestPtr<Derived>->TestPtr<Base> is UDC #1,
//                                              //        then TestPtr<Base>->Maybe is UDC #2
// With convertingConstructor=true:
//   Maybe<TestPtr<Base>> m = testPtrDerived;  // WORKS: TestPtr<Derived>->Maybe<TestPtr<Base>> is
//                                              //        a single conversion via Maybe's converting ctor

KJ_TEST("Maybe convertingConstructor enables implicit two-step conversion") {
  // This test verifies that MaybeTraits::convertingConstructor=true allows implicit conversion
  // from TestPtr<Derived> to Maybe<TestPtr<Base>>. Without convertingConstructor, this would
  // require two user-defined conversions and fail to compile.
  //
  // TestPtr has convertingConstructor=true in its MaybeTraits, mimicking Own<T>'s behavior.

  // Direct construction: TestPtr<Derived> -> Maybe<TestPtr<Base>>
  {
    TestPtr<Derived> derived(new Derived(42));
    Maybe<TestPtr<Base>> m = kj::mv(derived);  // Implicit conversion!
    KJ_EXPECT(m != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 42);
  }

  // Return from function - the primary use case for convertingConstructor
  {
    auto makeWidget = []() -> Maybe<TestPtr<Base>> {
      return TestPtr<Derived>(new Derived(123));  // No braces needed!
    };
    Maybe<TestPtr<Base>> m = makeWidget();
    KJ_EXPECT(m != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 123);
  }

  // Assignment from TestPtr<Derived> to Maybe<TestPtr<Base>> (empty Maybe)
  {
    Maybe<TestPtr<Base>> m;
    m = TestPtr<Derived>(new Derived(99));
    KJ_EXPECT(m != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 99);
  }

  // Assignment from TestPtr<Derived> to Maybe<TestPtr<Base>> (valueful Maybe)
  // This exercises the delegation path in operator=(U&&): since TestPtr<Base> has
  // operator=(TestPtr<Derived>&&), Maybe delegates to it via `*ptr = kj::fwd<U>(value)`.
  {
    Maybe<TestPtr<Base>> m = TestPtr<Base>(new Base(42));
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 42);
    m = TestPtr<Derived>(new Derived(99));
    KJ_EXPECT(m != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 99);
  }

  // Converting assignment follows the explicitness of the converting constructor: TestPtr's
  // raw-pointer constructor is explicit, so a raw pointer must be wrapped before assignment.
  {
    static_assert(_::ConstructibleFrom<Maybe<TestPtr<Base>>, Base*>);
    static_assert(!canConvert<Base*, Maybe<TestPtr<Base>>>());
    static_assert(!_::AssignableFrom<Maybe<TestPtr<Base>>, Base*>);
    static_assert(!_::AssignableFrom<Maybe<TestPtr<Base>>, Derived*>);
    static_assert(_::AssignableFrom<Maybe<TestPtr<Base>>, TestPtr<Derived>>);

    Maybe<TestPtr<Base>> m(new Base(42));
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 42);
    m = TestPtr<Base>(new Derived(99));
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 99);
  }
}

// =======================================================================================
// Maybe<T> -> Maybe<U&> reference conversion via MaybeTraits::dereferencingConversion
//
// This test uses TestPtr (defined above) which is a standalone smart pointer type
// that doesn't depend on memory.h. This tests the dereferencingConversion mechanism in isolation.

// Types for testing reference conversion with inheritance
struct RefBase {
  int value;
  explicit RefBase(int v): value(v) {}
  virtual ~RefBase() = default;
};

struct RefDerived: RefBase {
  explicit RefDerived(int v): RefBase(v) {}
};

KJ_TEST("Maybe<TestPtr<T>> implicit conversion to Maybe<U&> via dereferencingConversion") {
  // Maybe<TestPtr<T>> can implicitly convert to Maybe<U&> when MaybeTraits::dereferencingConversion
  // is true. The conversion uses operator*() to dereference the smart pointer.

  // Lvalue conversion
  {
    Maybe<TestPtr<RefDerived>> m = makeTestPtr(new RefDerived(42));
    Maybe<RefDerived&> ref = m;
    KJ_EXPECT(ref != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(ref).value == 42);

    // Modifying through the reference affects the pointed-to value
    KJ_ASSERT_NONNULL(ref).value = 100;
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 100);
  }

  // Conversion to base type reference
  {
    Maybe<TestPtr<RefDerived>> m = makeTestPtr(new RefDerived(42));
    Maybe<RefBase&> baseRef = m;  // Derived* converts to Base*
    KJ_EXPECT(baseRef != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(baseRef).value == 42);
  }

  // Empty conversion
  {
    Maybe<TestPtr<RefDerived>> empty;
    Maybe<RefDerived&> ref = empty;
    KJ_EXPECT(ref == kj::none);
  }

  // Const conversion
  {
    const Maybe<TestPtr<RefDerived>> m = makeTestPtr(new RefDerived(42));
    Maybe<const RefDerived&> ref = m;
    KJ_EXPECT(KJ_ASSERT_NONNULL(ref).value == 42);
  }

  // Function parameter passing (common use case)
  {
    auto processValue = [](Maybe<RefBase&> ref) -> bool {
      KJ_IF_SOME(v, ref) {
        v.value *= 2;
        return true;
      }
      return false;
    };

    Maybe<TestPtr<RefDerived>> m = makeTestPtr(new RefDerived(21));
    KJ_EXPECT(processValue(m));
    KJ_EXPECT(KJ_ASSERT_NONNULL(m)->value == 42);

    Maybe<TestPtr<RefDerived>> empty;
    KJ_EXPECT(!processValue(empty));
  }
}

// =======================================================================================
// Niche optimization tests

KJ_TEST("Maybe<MoveOnlyNiche> niche optimization") {
  // Verify that Maybe<MoveOnlyNiche> uses niche optimization (no size overhead).
  static_assert(sizeof(Maybe<MoveOnlyNiche>) == sizeof(MoveOnlyNiche),
      "Maybe<MoveOnlyNiche> should have no size overhead due to niche optimization");

  // Test empty state
  Maybe<MoveOnlyNiche> empty;
  KJ_EXPECT(empty == kj::none);

  // Test construction with value
  Maybe<MoveOnlyNiche> a = MoveOnlyNiche(42);
  KJ_EXPECT(a != kj::none);

  KJ_IF_SOME(v, a) {
    KJ_EXPECT(v.value == 42);
  } else {
    KJ_FAIL_EXPECT("should have value");
  }

  // Test move semantics
  Maybe<MoveOnlyNiche> b = kj::mv(a);
  KJ_EXPECT(a == kj::none);  // moved-from should be none
  KJ_EXPECT(b != kj::none);

  KJ_IF_SOME(v, b) {
    KJ_EXPECT(v.value == 42);
  } else {
    KJ_FAIL_EXPECT("should have value");
  }

  // Test assignment to none
  b = kj::none;
  KJ_EXPECT(b == kj::none);

  // Test emplace
  b.emplace(123);
  KJ_EXPECT(b != kj::none);
  KJ_IF_SOME(v, b) {
    KJ_EXPECT(v.value == 123);
  } else {
    KJ_FAIL_EXPECT("should have value");
  }
}

KJ_TEST("Maybe<NonMoveableNiche> niche optimization") {
  // Verify that Maybe<NonMoveableNiche> uses niche optimization (no size overhead).
  static_assert(sizeof(Maybe<NonMoveableNiche>) == sizeof(NonMoveableNiche),
      "Maybe<NonMoveableNiche> should have no size overhead due to niche optimization");

  // NOTE: Ideally, Maybe<NonMoveableNiche> would itself be non-moveable, but the current
  // niche-optimized Maybe implementation doesn't conditionally delete its move/copy constructors.
  // This is a known limitation. The type traits report it as moveable/copyable even though
  // attempting to actually move/copy would fail to compile.

  // Test empty state
  Maybe<NonMoveableNiche> empty;
  KJ_EXPECT(empty == kj::none);

  // Test emplace (the only way to set a value for non-moveable types)
  Maybe<NonMoveableNiche> a;
  a.emplace(42);
  KJ_EXPECT(a != kj::none);

  KJ_IF_SOME(v, a) {
    KJ_EXPECT(v.value == 42);
  } else {
    KJ_FAIL_EXPECT("should have value");
  }

  // Test assignment to none
  a = kj::none;
  KJ_EXPECT(a == kj::none);

  // Test emplace again
  a.emplace(123);
  KJ_EXPECT(a != kj::none);
  KJ_IF_SOME(v, a) {
    KJ_EXPECT(v.value == 123);
  } else {
    KJ_FAIL_EXPECT("should have value");
  }
}

KJ_TEST("Maybe niche-optimized KJ_IF_SOME(v, kj::mv(m)) clears source to none") {
  // NullableValue's move constructor clears the source to the none state.
  // For niche-optimized types, this calls destroy() which dtors the moved-from value and
  // initNones the storage. For NicheInt (whose move ctor just copies the int), the source
  // would normally still look set — but NullableValue's move ctor explicitly clears it.
  static_assert(sizeof(Maybe<NicheInt>) == sizeof(NicheInt), "Should be niche-optimized");

  Maybe<NicheInt> m = NicheInt(42);
  KJ_EXPECT(m != kj::none);

  KJ_IF_SOME(v, kj::mv(m)) {
    KJ_EXPECT(v.value == 42);
  } else {
    KJ_FAIL_EXPECT("should have value");
  }

  // m is none after KJ_IF_SOME(v, kj::mv(m)) — NullableValue's move ctor clears the source.
  KJ_EXPECT(m == kj::none);

  // Same behavior for Maybe-to-Maybe move.
  Maybe<NicheInt> m2 = NicheInt(100);
  Maybe<NicheInt> m3 = kj::mv(m2);
  KJ_EXPECT(m3 != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(m3).value == 100);
  KJ_EXPECT(m2 == kj::none);
}

KJ_TEST("Maybe conversion between niche-optimized and non-niche-optimized types") {
  // Test converting between Maybe<NicheInt> and Maybe<NonNicheInt>.
  // NicheInt is niche-optimized (uses -1 as none), NonNicheInt is not.
  // Conversion goes through int, requiring two user-defined conversions, so it is explicit.
  static_assert(!canConvert<Maybe<NicheInt>, Maybe<NonNicheInt>>());
  static_assert(!canConvert<Maybe<NonNicheInt>, Maybe<NicheInt>>());

  static_assert(sizeof(Maybe<NicheInt>) == sizeof(NicheInt),
      "NicheInt should be niche-optimized");
  static_assert(sizeof(Maybe<NonNicheInt>) > sizeof(NonNicheInt),
      "NonNicheInt should NOT be niche-optimized");

  // Test niche -> non-niche conversion (move)
  {
    Maybe<NicheInt> niche = NicheInt(42);
    Maybe<NonNicheInt> nonNiche(kj::mv(niche));
    KJ_EXPECT(nonNiche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(nonNiche).value == 42);
  }

  // Test niche -> non-niche conversion (copy)
  {
    Maybe<NicheInt> niche = NicheInt(42);
    Maybe<NonNicheInt> nonNiche(niche);
    KJ_EXPECT(nonNiche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(nonNiche).value == 42);
    // Original should still have value
    KJ_EXPECT(niche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(niche).value == 42);
  }

  // Test niche -> non-niche conversion from none
  {
    Maybe<NicheInt> niche;
    KJ_EXPECT(niche == kj::none);
    Maybe<NonNicheInt> nonNiche(kj::mv(niche));
    KJ_EXPECT(nonNiche == kj::none);
  }

  // Test non-niche -> niche conversion (move)
  {
    Maybe<NonNicheInt> nonNiche = NonNicheInt(42);
    Maybe<NicheInt> niche(kj::mv(nonNiche));
    KJ_EXPECT(niche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(niche).value == 42);
  }

  // Test non-niche -> niche conversion (copy)
  {
    Maybe<NonNicheInt> nonNiche = NonNicheInt(42);
    Maybe<NicheInt> niche(nonNiche);
    KJ_EXPECT(niche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(niche).value == 42);
    // Original should still have value
    KJ_EXPECT(nonNiche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(nonNiche).value == 42);
  }

  // Test non-niche -> niche conversion from none
  {
    Maybe<NonNicheInt> nonNiche;
    KJ_EXPECT(nonNiche == kj::none);
    Maybe<NicheInt> niche(kj::mv(nonNiche));
    KJ_EXPECT(niche == kj::none);
  }

  // Cross-type assignment follows the explicitness of construction, so construct first.
  static_assert(!_::AssignableFrom<Maybe<NonNicheInt>, Maybe<NicheInt>>);
  static_assert(!_::AssignableFrom<Maybe<NonNicheInt>, Maybe<NicheInt>&>);
  static_assert(!_::AssignableFrom<Maybe<NicheInt>, Maybe<NonNicheInt>>);
  static_assert(!_::AssignableFrom<Maybe<NicheInt>, const Maybe<NonNicheInt>&>);

  // Test niche -> non-niche assignment (move)
  {
    Maybe<NicheInt> niche = NicheInt(42);
    Maybe<NonNicheInt> nonNiche;
    nonNiche = Maybe<NonNicheInt>(kj::mv(niche));
    KJ_EXPECT(nonNiche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(nonNiche).value == 42);
  }

  // Test niche -> non-niche assignment (copy)
  {
    Maybe<NicheInt> niche = NicheInt(42);
    Maybe<NonNicheInt> nonNiche;
    nonNiche = Maybe<NonNicheInt>(niche);
    KJ_EXPECT(nonNiche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(nonNiche).value == 42);
  }

  // Test niche -> non-niche assignment from none
  {
    Maybe<NicheInt> niche;
    Maybe<NonNicheInt> nonNiche = NonNicheInt(99);
    nonNiche = Maybe<NonNicheInt>(kj::mv(niche));
    KJ_EXPECT(nonNiche == kj::none);
  }

  // Test non-niche -> niche assignment (move)
  {
    Maybe<NonNicheInt> nonNiche = NonNicheInt(42);
    Maybe<NicheInt> niche;
    niche = Maybe<NicheInt>(kj::mv(nonNiche));
    KJ_EXPECT(niche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(niche).value == 42);
  }

  // Test non-niche -> niche assignment (copy)
  {
    Maybe<NonNicheInt> nonNiche = NonNicheInt(42);
    Maybe<NicheInt> niche;
    niche = Maybe<NicheInt>(nonNiche);
    KJ_EXPECT(niche != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(niche).value == 42);
  }

  // Test non-niche -> niche assignment from none
  {
    Maybe<NonNicheInt> nonNiche;
    Maybe<NicheInt> niche = NicheInt(99);
    niche = Maybe<NicheInt>(kj::mv(nonNiche));
    KJ_EXPECT(niche == kj::none);
  }
}

KJ_TEST("Maybe<NoneThrowingNiche> never constructs from none state") {
  // Verify that NullableValue never tries to move/copy construct from a none value.
  // NoneThrowingNiche throws if you try to construct from its none state (value == 0).
  // If any of these operations throw, the test fails.
  static_assert(sizeof(Maybe<NoneThrowingNiche>) == sizeof(NoneThrowingNiche),
      "Should be niche-optimized");

  // Move-construct from empty Maybe
  {
    Maybe<NoneThrowingNiche> empty;
    KJ_EXPECT(empty == kj::none);
    Maybe<NoneThrowingNiche> moved = kj::mv(empty);  // Should NOT throw
    KJ_EXPECT(moved == kj::none);
  }

  // Copy-construct from empty Maybe
  {
    Maybe<NoneThrowingNiche> empty;
    KJ_EXPECT(empty == kj::none);
    Maybe<NoneThrowingNiche> copied = empty;  // Should NOT throw
    KJ_EXPECT(copied == kj::none);
  }

  // Move-assign from empty Maybe
  {
    Maybe<NoneThrowingNiche> empty;
    Maybe<NoneThrowingNiche> target = NoneThrowingNiche(42);
    KJ_EXPECT(target != kj::none);
    target = kj::mv(empty);  // Should NOT throw
    KJ_EXPECT(target == kj::none);
  }

  // Copy-assign from empty Maybe
  {
    Maybe<NoneThrowingNiche> empty;
    Maybe<NoneThrowingNiche> target = NoneThrowingNiche(42);
    KJ_EXPECT(target != kj::none);
    target = empty;  // Should NOT throw
    KJ_EXPECT(target == kj::none);
  }

  // Move-construct from non-empty Maybe (should work, source becomes none)
  {
    Maybe<NoneThrowingNiche> src = NoneThrowingNiche(42);
    Maybe<NoneThrowingNiche> dst = kj::mv(src);
    KJ_EXPECT(dst != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(dst).value == 42);
    // src is now none - Maybe-to-Maybe move always sets source to none.
    // The key point is that NullableValue's move constructor moved from the value WITHOUT
    // throwing (because we don't construct from the none state), and then Maybe set src to none.
    KJ_EXPECT(src == kj::none);
  }

  // Copy-construct from non-empty Maybe
  {
    Maybe<NoneThrowingNiche> src = NoneThrowingNiche(42);
    Maybe<NoneThrowingNiche> dst = src;
    KJ_EXPECT(dst != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(dst).value == 42);
    KJ_EXPECT(src != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(src).value == 42);
  }
}

KJ_TEST("noneIsMoveSafe=true: T's move ctor is called unconditionally") {
  // When noneIsMoveSafe is true, NullableValue's move constructor unconditionally calls T's
  // move constructor — even when the source is in the none state. This avoids a branch that
  // would create a phi-store optimization barrier in LLVM.
  static_assert(sizeof(Maybe<MoveCountNiche>) == sizeof(MoveCountNiche),
      "Should be niche-optimized");

  // Move from none: T's move ctor is called (unconditional move path).
  {
    MoveCountNiche::resetCounts();
    Maybe<MoveCountNiche> empty;
    KJ_EXPECT(empty == kj::none);
    Maybe<MoveCountNiche> moved = kj::mv(empty);
    KJ_EXPECT(moved == kj::none);
    // The unconditional move path calls T's move ctor even on the none value.
    KJ_EXPECT(MoveCountNiche::moveFromNoneCount == 1);
    KJ_EXPECT(MoveCountNiche::moveFromValueCount == 0);
  }

  // Move from value: T's move ctor is called, source becomes none.
  {
    Maybe<MoveCountNiche> src = MoveCountNiche(42);
    KJ_EXPECT(src != kj::none);
    MoveCountNiche::resetCounts();
    Maybe<MoveCountNiche> dst = kj::mv(src);
    KJ_EXPECT(dst != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(dst).value == 42);
    KJ_EXPECT(src == kj::none);
    KJ_EXPECT(MoveCountNiche::moveFromNoneCount == 0);
    KJ_EXPECT(MoveCountNiche::moveFromValueCount == 1);
  }

  // KJ_IF_SOME with move from value.
  {
    Maybe<MoveCountNiche> m = MoveCountNiche(7);
    MoveCountNiche::resetCounts();
    KJ_IF_SOME(v, kj::mv(m)) {
      KJ_EXPECT(v.value == 7);
    } else {
      KJ_FAIL_EXPECT("should have value");
    }
    KJ_EXPECT(m == kj::none);
    KJ_EXPECT(MoveCountNiche::moveFromNoneCount == 0);
    KJ_EXPECT(MoveCountNiche::moveFromValueCount == 1);
  }

  // KJ_IF_SOME with move from none.
  {
    MoveCountNiche::resetCounts();
    Maybe<MoveCountNiche> m;
    bool gotValue = false;
    KJ_IF_SOME(v, kj::mv(m)) {
      (void)v;
      gotValue = true;
    }
    KJ_EXPECT(!gotValue);
    // The unconditional move still happens internally, but the result is recognized as none.
    KJ_EXPECT(MoveCountNiche::moveFromNoneCount == 1);
    KJ_EXPECT(MoveCountNiche::moveFromValueCount == 0);
  }
}

KJ_TEST("noneIsMoveSafe=false: T's move ctor is never called on none") {
  // When noneIsMoveSafe is false, NullableValue's move constructor checks whether the source
  // is none before calling T's move constructor. This is verified by NoneThrowingNiche, which
  // throws if its move ctor is called on a none value.
  static_assert(sizeof(Maybe<NoneThrowingNiche>) == sizeof(NoneThrowingNiche),
      "Should be niche-optimized");

  // Move from none: T's move ctor is NOT called.
  {
    Maybe<NoneThrowingNiche> empty;
    KJ_EXPECT(empty == kj::none);
    // NoneThrowingNiche would throw if move ctor were called on none.
    Maybe<NoneThrowingNiche> moved = kj::mv(empty);
    KJ_EXPECT(moved == kj::none);
  }

  // Move from value: T's move ctor IS called (source is not none).
  {
    Maybe<NoneThrowingNiche> src = NoneThrowingNiche(42);
    Maybe<NoneThrowingNiche> dst = kj::mv(src);
    KJ_EXPECT(dst != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(dst).value == 42);
    KJ_EXPECT(src == kj::none);
  }

  // KJ_IF_SOME with move from none: no throw.
  {
    Maybe<NoneThrowingNiche> m;
    bool gotValue = false;
    KJ_IF_SOME(v, kj::mv(m)) {
      (void)v;
      gotValue = true;
    }
    KJ_EXPECT(!gotValue);
  }
}

KJ_TEST("Maybe never destroys none values") {
  // Verify that NullableValue never calls T's destructor on a none value.
  // This is important because it allows T's destructor to assume it is always
  // destroying a valid (non-none) value, simplifying RAII types.
  static_assert(sizeof(Maybe<NoneDestructorCounter>) == sizeof(NoneDestructorCounter),
      "Should be niche-optimized");

  NoneDestructorCounter::nonNoneDestroyCount = 0;
  NoneDestructorCounter::noneDestroyCount = 0;

  // Test 1: Creating and destroying an empty Maybe
  {
    Maybe<NoneDestructorCounter> empty;
    KJ_EXPECT(empty == kj::none);
  }
  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);
  KJ_EXPECT(NoneDestructorCounter::nonNoneDestroyCount == 0);

  // Test 2: Creating a value via emplace, then destroying it
  {
    Maybe<NoneDestructorCounter> m;
    m.emplace(42);
    KJ_EXPECT(m != kj::none);
  }
  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);
  KJ_EXPECT(NoneDestructorCounter::nonNoneDestroyCount == 1);

  NoneDestructorCounter::nonNoneDestroyCount = 0;

  // Test 3: Assigning none to a value (should destroy the value, not create a none to destroy)
  {
    Maybe<NoneDestructorCounter> m;
    m.emplace(42);
    m = kj::none;
    KJ_EXPECT(m == kj::none);
  }
  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);
  KJ_EXPECT(NoneDestructorCounter::nonNoneDestroyCount == 1);  // Just the value, not the none

  NoneDestructorCounter::nonNoneDestroyCount = 0;

  // Test 4: Assigning none to none (should not call any destructor)
  {
    Maybe<NoneDestructorCounter> m;
    m = kj::none;
    KJ_EXPECT(m == kj::none);
  }
  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);
  KJ_EXPECT(NoneDestructorCounter::nonNoneDestroyCount == 0);

  // Test 5: Emplace on none (should not destroy the none first)
  {
    Maybe<NoneDestructorCounter> m;
    m.emplace(42);
    KJ_EXPECT(m != kj::none);
  }
  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);
  KJ_EXPECT(NoneDestructorCounter::nonNoneDestroyCount == 1);  // Just the emplaced value

  NoneDestructorCounter::nonNoneDestroyCount = 0;

  // Test 6: Move from Maybe leaves source as none, but doesn't destroy the none
  {
    Maybe<NoneDestructorCounter> src;
    src.emplace(42);
    Maybe<NoneDestructorCounter> dst = kj::mv(src);
    KJ_EXPECT(src == kj::none);
    KJ_EXPECT(dst != kj::none);
  }
  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);
  // Destructions: src's moved-from value (-1) when assigned to none, then dst's value (42) at end
  KJ_EXPECT(NoneDestructorCounter::nonNoneDestroyCount == 2);

  NoneDestructorCounter::nonNoneDestroyCount = 0;

  // Test 7: Multiple emplace calls (each should destroy the previous value, not any none)
  {
    Maybe<NoneDestructorCounter> m;
    m.emplace(1);
    m.emplace(2);
    m.emplace(3);
  }
  KJ_EXPECT(NoneDestructorCounter::noneDestroyCount == 0);
  KJ_EXPECT(NoneDestructorCounter::nonNoneDestroyCount == 3);  // Values 1, 2, and 3
}

// =======================================================================================
// Exception safety tests for niche-optimized Maybe<T>
//
// These tests verify that if a constructor or destructor throws, the Maybe is left in a
// valid none state. This is important because niche-optimized Maybe doesn't have a separate
// bool flag, so we can't just "mark as unset" - we must actually construct a none value.

// A type that can be configured to throw during construction or destruction.
// Uses value == 0 as the "none" niche state.
// value == -1 is the "moved-from" state (not none, needs destruction).
struct ThrowingNiche {
  int value;
  bool throwOnDestroy = false;

  static bool throwOnConstruct;
  static bool throwOnMovedFromDestroy;  // Throw when destroying moved-from value (value == -1)

  explicit ThrowingNiche(int v): value(v) {
    if (throwOnConstruct && v != 0) {  // Don't throw for none value (v == 0)
      throw std::runtime_error("constructor throw");
    }
  }

  ThrowingNiche(ThrowingNiche&& other): value(other.value), throwOnDestroy(other.throwOnDestroy) {
    // Set to moved-from state (-1), NOT to none state (0).
    // This means the moved-from object still needs destruction.
    other.value = -1;
    other.throwOnDestroy = false;
    if (throwOnConstruct && value != 0) {
      throw std::runtime_error("move constructor throw");
    }
  }

  ~ThrowingNiche() noexcept(false) {
    if (throwOnDestroy) {
      throwOnDestroy = false;
      throw std::runtime_error("destructor throw");
    }
    if (throwOnMovedFromDestroy && value == -1) {
      throwOnMovedFromDestroy = false;  // Only throw once
      throw std::runtime_error("moved-from destructor throw");
    }
  }

  KJ_DISALLOW_COPY(ThrowingNiche);

  friend struct MaybeTraits<ThrowingNiche>;
};

bool ThrowingNiche::throwOnConstruct = false;
bool ThrowingNiche::throwOnMovedFromDestroy = false;

}  // namespace (anonymous)

template <>
struct MaybeTraits<ThrowingNiche> {
  // Niche optimization: value == 0 is the "none" state
  static void initNone(ThrowingNiche* ptr) noexcept { kj::ctor(*ptr, 0); }
  static bool isNone(const ThrowingNiche& m) noexcept { return m.value == 0; }
  static constexpr bool noneIsMoveSafe = false;
};

namespace {

KJ_TEST("Maybe<ThrowingNiche> exception safety - constructor throws in emplace") {
  // Verify that if ctor throws during emplace, the Maybe is left in none state.
  static_assert(sizeof(Maybe<ThrowingNiche>) == sizeof(ThrowingNiche),
      "Should be niche-optimized");

  ThrowingNiche::throwOnConstruct = false;

  Maybe<ThrowingNiche> m;
  m.emplace(42);
  KJ_EXPECT(m != kj::none);

  // Now make the next constructor throw
  ThrowingNiche::throwOnConstruct = true;

  bool caught = false;
  try {
    m.emplace(99);  // Should throw
  } catch (const std::runtime_error& e) {
    caught = true;
    KJ_EXPECT(kj::StringPtr(e.what()) == "constructor throw");
  }

  KJ_EXPECT(caught);
  KJ_EXPECT(m == kj::none);  // Should be in none state after throw

  ThrowingNiche::throwOnConstruct = false;
}

KJ_TEST("Maybe<ThrowingNiche> exception safety - destructor throws in emplace") {
  // Verify that if dtor throws during emplace, the Maybe is left in none state.
  ThrowingNiche::throwOnConstruct = false;

  Maybe<ThrowingNiche> m;
  m.emplace(42);
  KJ_EXPECT(m != kj::none);

  // Set up the value to throw on destruction
  KJ_ASSERT_NONNULL(m).throwOnDestroy = true;

  bool caught = false;
  try {
    m.emplace(99);  // Destructor of old value should throw
  } catch (const std::runtime_error& e) {
    caught = true;
    KJ_EXPECT(kj::StringPtr(e.what()) == "destructor throw");
  }

  KJ_EXPECT(caught);
  KJ_EXPECT(m == kj::none);  // Should be in none state after throw
}

KJ_TEST("Maybe<ThrowingNiche> exception safety - constructor throws in assignment") {
  // Verify that if ctor throws during assignment, the target Maybe is unchanged (strong exception
  // guarantee). The assignment operator extracts from `other` first into a temp, so if that
  // extraction throws, `this` is unchanged.
  ThrowingNiche::throwOnConstruct = false;

  Maybe<ThrowingNiche> m;
  m.emplace(42);
  KJ_EXPECT(m != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(m).value == 42);

  Maybe<ThrowingNiche> other;
  other.emplace(99);
  KJ_EXPECT(other != kj::none);

  // Make move constructor throw
  ThrowingNiche::throwOnConstruct = true;

  bool caught = false;
  try {
    m = kj::mv(other);  // Move ctor should throw during extraction
  } catch (const std::runtime_error& e) {
    caught = true;
    KJ_EXPECT(kj::StringPtr(e.what()) == "move constructor throw");
  }

  KJ_EXPECT(caught);
  // Strong exception guarantee: m is unchanged
  KJ_EXPECT(m != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(m).value == 42);

  ThrowingNiche::throwOnConstruct = false;
}

KJ_TEST("Maybe<ThrowingNiche> exception safety - destructor throws in assignment") {
  // Verify that if dtor throws during assignment, the Maybe is left in none state.
  ThrowingNiche::throwOnConstruct = false;

  Maybe<ThrowingNiche> m;
  m.emplace(42);
  KJ_EXPECT(m != kj::none);

  // Set up the value to throw on destruction
  KJ_ASSERT_NONNULL(m).throwOnDestroy = true;

  Maybe<ThrowingNiche> other;
  other.emplace(99);
  KJ_EXPECT(other != kj::none);

  bool caught = false;
  try {
    m = kj::mv(other);  // Destructor of old value should throw
  } catch (const std::runtime_error& e) {
    caught = true;
    KJ_EXPECT(kj::StringPtr(e.what()) == "destructor throw");
  }

  KJ_EXPECT(caught);
  KJ_EXPECT(m == kj::none);  // Should be in none state after throw
}

KJ_TEST("Maybe<ThrowingNiche> exception safety - destructor throws in assign-to-none") {
  // Verify that if dtor throws when assigning to none, the Maybe is left in none state.
  ThrowingNiche::throwOnConstruct = false;

  Maybe<ThrowingNiche> m;
  m.emplace(42);
  KJ_EXPECT(m != kj::none);

  // Set up the value to throw on destruction
  KJ_ASSERT_NONNULL(m).throwOnDestroy = true;

  bool caught = false;
  try {
    m = kj::none;  // Destructor should throw
  } catch (const std::runtime_error& e) {
    caught = true;
    KJ_EXPECT(kj::StringPtr(e.what()) == "destructor throw");
  }

  KJ_EXPECT(caught);
  KJ_EXPECT(m == kj::none);  // Should be in none state after throw
}

KJ_TEST("Maybe<ThrowingNiche> exception safety - source destructor throws in move-assignment") {
  // Verify that if the source's dtor throws during move-assignment, we don't have memory
  // corruption or double-frees.
  //
  // Maybe::operator=(Maybe&&) uses KJ_IF_SOME, which materializes a NullableValue temp via the
  // move constructor. The move ctor moves the value out of the source, then calls
  // other.destroy() to clear the source. For ThrowingNiche, the moved-from value has
  // value == -1 (not the none state 0), so destroy() calls the dtor which throws.
  // The exception happens during the KJ_IF_SOME evaluation, before *this is touched.
  //
  // After the exception:
  // - dst is unchanged (strong exception guarantee)
  // - src may be in an indeterminate state (but shouldn't be double-destroyed)
  ThrowingNiche::throwOnConstruct = false;
  ThrowingNiche::throwOnMovedFromDestroy = false;

  Maybe<ThrowingNiche> src;
  src.emplace(42);

  Maybe<ThrowingNiche> dst;

  // Set up to throw when destroying the moved-from value (value == -1).
  ThrowingNiche::throwOnMovedFromDestroy = true;

  bool caught = false;
  try {
    dst = kj::mv(src);  // Move throws when destroying moved-from src during extraction
  } catch (const std::runtime_error& e) {
    caught = true;
    KJ_EXPECT(kj::StringPtr(e.what()) == "moved-from destructor throw");
  }

  KJ_EXPECT(caught);
  // dst is unchanged (strong exception guarantee)
  KJ_EXPECT(dst == kj::none);
  // src may be in a moved-from state, but the test passing (no crash) means no double-free

  ThrowingNiche::throwOnMovedFromDestroy = false;  // Clean up
}

// =======================================================================================
// Tests for self-ownership safety in Maybe assignment operators
//
// These tests verify that Maybe's assignment operators are safe when `this` owns `other`.
// For example: head = kj::mv(head->next) where head owns the node containing next.
// Without proper handling, destroying `this`'s old value before accessing `other` causes
// use-after-free.

KJ_TEST("Maybe<Own<T>> move-assignment is safe when this owns other") {
  // Test: head = kj::mv(head->next) where head owns the node containing next.
  // This is niche-optimized (Own<T> uses nullptr as none state).

  struct ListNode {
    int value;
    Maybe<Own<ListNode>> next;
    ListNode(int v): value(v) {}
  };

  Maybe<Own<ListNode>> head = heap<ListNode>(1);
  KJ_ASSERT_NONNULL(head)->next = heap<ListNode>(2);
  KJ_ASSERT_NONNULL(KJ_ASSERT_NONNULL(head)->next)->next = heap<ListNode>(3);

  // Advance head to next - this would be use-after-free without a correctly implemented
  // assignment operator
  KJ_IF_SOME(node, head) {
    head = kj::mv(node->next);
  }

  KJ_EXPECT(head != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(head)->value == 2);

  // Do it again
  KJ_IF_SOME(node, head) {
    head = kj::mv(node->next);
  }

  KJ_EXPECT(head != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(head)->value == 3);

  // And once more - should become none
  KJ_IF_SOME(node, head) {
    head = kj::mv(node->next);
  }

  KJ_EXPECT(head == kj::none);
}

KJ_TEST("Maybe<Own<T>> copy-assignment is safe when this owns other") {
  // Test copy-assignment where `other` is inside `this`'s value.

  struct CopyableNode {
    int value;
    Maybe<Own<CopyableNode>> next;

    CopyableNode(int v): value(v) {}
    CopyableNode(const CopyableNode& other): value(other.value) {
      KJ_IF_SOME(n, other.next) {
        next = heap<CopyableNode>(*n);
      }
    }
    CopyableNode& operator=(const CopyableNode&) = delete;
    // CopyableNode is copy-constructible (deep copy) but not copy-assignable, because the default
    // copy-assignment for Maybe<Own<CopyableNode>> can't copy Own<CopyableNode>.
  };

  Maybe<CopyableNode> head = CopyableNode(1);
  KJ_ASSERT_NONNULL(head).next = heap<CopyableNode>(2);

  // Copy-assign from a value inside this - would be use-after-free without fix
  KJ_IF_SOME(node, head) {
    KJ_IF_SOME(nextNode, node.next) {
      head = *nextNode;  // Copy from *next into head
    }
  }

  KJ_EXPECT(head != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(head).value == 2);
}

KJ_TEST("Maybe<T> T-value move-assignment is safe when this owns other") {
  // Test operator=(T&&) where the T value is inside this's current value.

  struct Node {
    int value;
    Maybe<Own<Node>> next;
    Node(int v): value(v) {}
  };

  // Create a Maybe that owns a Node, which owns another Node
  Maybe<Node> head = Node(1);
  KJ_ASSERT_NONNULL(head).next = heap<Node>(2);

  // Move-assign from the inner Node to head
  KJ_IF_SOME(node, head) {
    KJ_IF_SOME(next, node.next) {
      head = kj::mv(*next);  // operator=(T&&) where T is inside head's value
    }
  }

  KJ_EXPECT(head != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(head).value == 2);
}

KJ_TEST("Maybe<T> T-value copy-assignment is safe when this owns other") {
  // Test operator=(const T&) where the T value is inside this's current value.

  struct Node {
    int value;
    Maybe<Own<Node>> next;
    Node(int v): value(v) {}
    Node(const Node& other): value(other.value) {
      // Deep copy
      KJ_IF_SOME(n, other.next) {
        next = heap<Node>(*n);
      }
    }
    Node& operator=(const Node&) = delete;
    // Node is copy-constructible (deep copy) but not copy-assignable, because the default
    // copy-assignment for Maybe<Own<Node>> can't copy Own<Node>.
  };

  // Create a Maybe that owns a Node, which owns another Node
  Maybe<Node> head = Node(1);
  KJ_ASSERT_NONNULL(head).next = heap<Node>(2);

  // Copy-assign from the inner Node to head. Node isn't move-assignable (its copy-assignment is
  // deleted and the implicit move-assignment is suppressed), so Maybe falls back to
  // copy-constructing a temporary then emplacing.
  KJ_IF_SOME(node, head) {
    KJ_IF_SOME(next, node.next) {
      head = *next;  // operator=(const T&) where T is inside head's value
    }
  }

  KJ_EXPECT(head != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(head).value == 2);
}

// =======================================================================================
// Cross-type conversion and assignment tests

KJ_TEST("Maybe conversions preserve explicitness") {
  struct ExplicitInt {
    explicit ExplicitInt(int value): value(value) {}
    int value;
  };
  struct ExplicitToInt {
    explicit operator int() & { return 123; }
    explicit operator int() const & { return 456; }
    explicit operator int() && { return 789; }
  };
  auto check = []<typename To, typename From>() {
    static_assert(_::ConstructibleFrom<To, From&>);
    static_assert(_::ConstructibleFrom<To, const From&>);
    static_assert(_::ConstructibleFrom<To, From>);
    static_assert(!canConvert<From&, To>());
    static_assert(!canConvert<const From&, To>());
    static_assert(!canConvert<From, To>());
    // Assignment follows the same explicitness as construction.
    static_assert(!_::AssignableFrom<To, From&>);
    static_assert(!_::AssignableFrom<To, const From&>);
    static_assert(!_::AssignableFrom<To, From>);
  };
  check.template operator()<Maybe<ExplicitInt>, Maybe<int>>();
  check.template operator()<Maybe<ExplicitInt>, Maybe<int&>>();
  check.template operator()<Maybe<int>, Maybe<ExplicitToInt>>();

  Maybe<int> source = 42;
  const auto& constSource = source;
  KJ_EXPECT(Maybe<ExplicitInt>(source).assertSome().value == 42);
  KJ_EXPECT(Maybe<ExplicitInt>(constSource).assertSome().value == 42);
  KJ_EXPECT(Maybe<ExplicitInt>(kj::mv(source)).assertSome().value == 42);
  KJ_EXPECT(source == kj::none);
  KJ_EXPECT(Maybe<ExplicitInt>(source) == kj::none);

  // Explicit conversions can still be assigned by constructing first.
  Maybe<int> assignSource = 43;
  Maybe<ExplicitInt> assigned;
  assigned = Maybe<ExplicitInt>(assignSource);
  KJ_EXPECT(assigned.assertSome().value == 43);
  assignSource = kj::none;
  assigned = Maybe<ExplicitInt>(assignSource);
  KJ_EXPECT(assigned == kj::none);

  Maybe<ExplicitToInt> qualified;
  qualified.emplace();
  const auto& constQualified = qualified;
  KJ_EXPECT(Maybe<int>(qualified).assertSome() == 123);
  KJ_EXPECT(Maybe<int>(constQualified).assertSome() == 456);
  KJ_EXPECT(Maybe<int>(kj::mv(qualified)).assertSome() == 789);
  KJ_EXPECT(qualified == kj::none);

  ExplicitToInt referent;
  Maybe<ExplicitToInt&> reference = referent;
  KJ_EXPECT(Maybe<int>(kj::mv(reference)).assertSome() == 123);
  KJ_EXPECT(reference == kj::none);
}

KJ_TEST("Maybe conversions follow the contained value's reference qualification") {
  Maybe<RefQualifiedToInt> source;
  source.emplace();
  Maybe<int> mutableValue = source;
  KJ_EXPECT(mutableValue.assertSome() == 123);
  KJ_EXPECT(source != kj::none);

  const auto& constSource = source;
  Maybe<int> constValue = constSource;
  KJ_EXPECT(constValue.assertSome() == 456);
  KJ_EXPECT(source != kj::none);

  Maybe<int> movedValue = kj::mv(source);
  KJ_EXPECT(movedValue.assertSome() == 789);
  KJ_EXPECT(source == kj::none);

  RefQualifiedToInt referent;
  Maybe<RefQualifiedToInt&> reference = referent;
  Maybe<int> copiedReferent = kj::mv(reference);
  KJ_EXPECT(copiedReferent.assertSome() == 123);
  KJ_EXPECT(reference == kj::none);

  Maybe<MutableToInt> mutableSource = MutableToInt{42};
  Maybe<int> value = mutableSource;
  KJ_EXPECT(value.assertSome() == 42);
  value = mutableSource;
  KJ_EXPECT(value.assertSome() == 42);
  KJ_EXPECT(mutableSource.assertSome().value == 42);
  mutableSource = kj::none;
  value = mutableSource;
  KJ_EXPECT(value == kj::none);
}

KJ_TEST("Maybe implicitly converts owning values to borrowed pointer values") {
  Maybe<Array<int>> owner = kj::heapArray<int>({12, 34});
  Maybe<ArrayPtr<int>> ptr = owner;
  KJ_EXPECT(ptr.assertSome().begin() == owner.assertSome().begin());
  ptr.assertSome()[0] = 56;
  KJ_EXPECT(owner.assertSome()[0] == 56);

  Maybe<ArrayPtr<int>> assigned;
  assigned = owner;
  KJ_EXPECT(assigned.assertSome()[0] == 56);
  const auto& constOwner = owner;
  Maybe<ArrayPtr<const int>> readonly = constOwner;
  KJ_EXPECT(readonly.assertSome()[1] == 34);

  Maybe<String> string = kj::str("hello");
  Maybe<StringPtr> text = string;
  KJ_EXPECT(text.assertSome().cStr() == string.assertSome().cStr());
  KJ_EXPECT(text.assertSome() == "hello");
}

KJ_TEST("Maybe cross-type conversions preserve empty sources") {
  Maybe<RefQualifiedToInt> empty;
  Maybe<int> mutableValue = empty;
  KJ_EXPECT(mutableValue == kj::none);
  const auto& constEmpty = empty;
  Maybe<int> constValue = constEmpty;
  KJ_EXPECT(constValue == kj::none);
  Maybe<int> movedValue = kj::mv(empty);
  KJ_EXPECT(movedValue == kj::none);
  KJ_EXPECT(empty == kj::none);

  Maybe<RefQualifiedToInt&> reference;
  Maybe<int> copiedReferent = kj::mv(reference);
  KJ_EXPECT(copiedReferent == kj::none);
  KJ_EXPECT(reference == kj::none);
}

KJ_TEST("Maybe<StringPtr> assigned from Maybe<String>") {
  // String is not copyable, so cross-type assignment must not try to copy the Maybe<String>.
  // Instead it should convert String -> StringPtr directly.

  // Copy-assignment from const Maybe<String>&
  Maybe<String> s = kj::str("hello");
  Maybe<StringPtr> sp;
  sp = s;
  KJ_EXPECT(KJ_ASSERT_NONNULL(sp) == "hello");
  KJ_EXPECT(s != kj::none);  // source unchanged

  // Note: Move-assignment (sp = kj::mv(s)) would leave sp with a dangling StringPtr because
  // StringPtr is non-owning and the String would be destroyed. This is expected behavior.
}

KJ_TEST("Cross-type Maybe assignment with move-only types") {
  // Test that cross-type assignment works with move-only types.
  // Own<Derived> -> Own<Base> is a common case.

  struct Base {
    int value;
    explicit Base(int v): value(v) {}
    virtual ~Base() = default;
  };
  struct Derived: Base {
    explicit Derived(int v): Base(v) {}
  };

  {
    // Move-assignment from Maybe<Own<Derived>>&& to Maybe<Own<Base>>
    Maybe<Own<Derived>> derived = heap<Derived>(42);
    Maybe<Own<Base>> base;
    base = kj::mv(derived);
    KJ_EXPECT(KJ_ASSERT_NONNULL(base)->value == 42);
    KJ_EXPECT(derived == kj::none);  // source nullified
  }

  {
    // Move-assignment when target already has a value
    Maybe<Own<Derived>> derived = heap<Derived>(99);
    Maybe<Own<Base>> base = heap<Base>(1);
    base = kj::mv(derived);
    KJ_EXPECT(KJ_ASSERT_NONNULL(base)->value == 99);
    KJ_EXPECT(derived == kj::none);
  }

  {
    // Moving a reference Maybe moves its referent and clears the reference.
    auto owner = heap<Derived>(123);
    Maybe<Own<Derived>&> derived = owner;
    Maybe<Own<Base>> base = heap<Base>(1);
    base = kj::mv(derived);
    KJ_EXPECT(base.assertSome()->value == 123);
    KJ_EXPECT(owner.get() == nullptr);
    KJ_EXPECT(derived == kj::none);
  }
}

KJ_TEST("Moved Maybe references assign from the referent's rvalue qualification") {
  struct RvalueToInt {
    operator int() && { int result = value; value = 0; return result; }
    int value = 123;
  };
  static_assert(_::AssignableFrom<Maybe<int>, Maybe<RvalueToInt&>>);
  static_assert(!_::AssignableFrom<Maybe<int>, Maybe<const RvalueToInt&>>);

  RvalueToInt referent;
  Maybe<RvalueToInt&> source = referent;
  Maybe<int> target;
  target = kj::mv(source);
  KJ_EXPECT(target.assertSome() == 123);
  KJ_EXPECT(referent.value == 0);
  KJ_EXPECT(source == kj::none);

  source = kj::none;
  target = kj::mv(source);
  KJ_EXPECT(target == kj::none);

  // If moving cannot convert, the referent is copied instead. The reference is still cleared.
  MutableToInt mutableReferent{456};
  Maybe<MutableToInt&> mutableSource = mutableReferent;
  target = kj::mv(mutableSource);
  KJ_EXPECT(target.assertSome() == 456);
  KJ_EXPECT(mutableSource == kj::none);
  KJ_EXPECT(mutableReferent.value == 456);

  struct ConstRvalueToInt {
    operator int() const && { return 789; }
  };
  const ConstRvalueToInt constReferent;
  Maybe<const ConstRvalueToInt&> constSource = constReferent;
  target = kj::mv(constSource);
  KJ_EXPECT(target.assertSome() == 789);
  KJ_EXPECT(constSource == kj::none);
}

KJ_TEST("Assigning from a moved Maybe reference stored inside the target's value") {
  // The source reference is cleared before the old value is destroyed, so it's safe for the source
  // to live inside the target's value.
  struct Node {
    int value;
    Own<Node> owned;
    Maybe<Own<Node>&> ref;
  };
  Maybe<Own<Node>> head = heap<Node>(Node { 1, heap<Node>(Node { 2, {}, {} }), {} });
  auto& first = *head.assertSome();
  first.ref = first.owned;
  head = kj::mv(first.ref);
  KJ_EXPECT(head.assertSome()->value == 2);
}

KJ_TEST("Maybe self-assignment is safe") {
  // Test that self-assignment (m = m) works correctly.

  {
    // Move self-assignment
    Maybe<int> m = 42;
    m = kj::mv(m);
    KJ_EXPECT(m != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m) == 42);
  }

  {
    // Copy self-assignment
    Maybe<int> m = 42;
    Maybe<int>& ref = m;
    m = ref;
    KJ_EXPECT(m != kj::none);
    KJ_EXPECT(KJ_ASSERT_NONNULL(m) == 42);
  }

  {
    // Self-assignment of none
    Maybe<int> m;
    m = kj::mv(m);
    KJ_EXPECT(m == kj::none);
  }
}

// =======================================================================================
// Tests for Maybe assignment delegation
//
// Maybe<T>'s assignment operators delegate to T's own assignment operators. This enables T to
// control the transition safely, including reentrancy from T's destructor (e.g., cascading
// destructions in an intrusive linked list like io-own.c++).

// Named constants for event encoding offsets.
static constexpr int MOVE = 100;    // move-construction offset
static constexpr int ASSIGN = 200;  // move-assignment offset

struct EventLoggerNiche {
  // A niche-optimized type that logs construction, move, and destruction events.
  // id == 0 is the none state (niche sentinel).
  //
  // Event encoding:
  //   +id            = explicit construction of value with this id
  //   +(id + MOVE)   = move construction (source had this id); source becomes id=0 (none/silent)
  //   +(id + ASSIGN) = move-assigned: new value installed with this id
  //   -(id + ASSIGN) = move-assigned: old value disposed with this id
  //   -id            = destruction of live (non-moved-from) value
  // Moved-from objects have id=0 (niche sentinel) so their destruction is silent.
  //
  // The move-assignment operator logs install-before-dispose: the new value is installed
  // (logged as +(id + ASSIGN)) before the old value is disposed (logged as -(oldId + ASSIGN)).
  int id;

  static int events[40];
  static int eventCount;

  explicit EventLoggerNiche(int id): id(id) {
    if (id != 0) events[eventCount++] = id;
  }
  EventLoggerNiche(EventLoggerNiche&& other) noexcept: id(other.id) {
    if (other.id != 0) events[eventCount++] = other.id + MOVE;
    other.id = 0;  // Must zero for niche sentinel.
  }
  EventLoggerNiche& operator=(EventLoggerNiche&& other) noexcept {
    int oldId = id;
    id = other.id;
    other.id = 0;
    if (id != 0) events[eventCount++] = id + ASSIGN;
    if (oldId != 0) events[eventCount++] = -(oldId + ASSIGN);
    return *this;
  }
  KJ_DISALLOW_COPY(EventLoggerNiche);

  ~EventLoggerNiche() {
    if (id != 0) {
      events[eventCount++] = -id;
    }
  }

  friend struct ::kj::MaybeTraits<EventLoggerNiche>;
};

int EventLoggerNiche::events[40] = {};
int EventLoggerNiche::eventCount = 0;

}  // namespace

template <>
struct MaybeTraits<EventLoggerNiche> {
  static void initNone(EventLoggerNiche* ptr) noexcept { kj::ctor(*ptr, 0); }
  static bool isNone(const EventLoggerNiche& m) noexcept { return m.id == 0; }
  static constexpr bool noneIsMoveSafe = true;
};

namespace {

struct EventLoggerNonNiche {
  // Non-niche version: uses the default isSet-based NullableValue.
  //
  // Event encoding:
  //   +id            = explicit construction of value with this id
  //   +(id + MOVE)   = move construction (source had this id); source keeps id, gets movedFrom=true
  //   +(id + ASSIGN) = move-assigned: new value installed with this id
  //   -(id + ASSIGN) = move-assigned: old value disposed with this id
  //   -id            = destruction of live (non-moved-from) value
  //   -(id + MOVE)   = destruction of moved-from value (source had this id)
  // Unlike niche types, moved-from non-niche objects are still "set" in NullableValue (isSet=true),
  // so their destructor DOES run. We use movedFrom to distinguish live vs moved-from destruction.
  //
  // The move-assignment operator logs install-before-dispose, matching EventLoggerNiche.
  // Disposal of a moved-from old value logs -(oldId + ASSIGN + MOVE). This case cannot occur
  // for niche types, because their moved-from state IS the none state (id=0), so NullableValue
  // sees no value to assign over.
  int id;
  bool movedFrom = false;

  static int events[40];
  static int eventCount;

  explicit EventLoggerNonNiche(int id): id(id) {
    events[eventCount++] = id;
  }
  EventLoggerNonNiche(EventLoggerNonNiche&& other) noexcept
      : id(other.id) {
    if (other.id != 0) events[eventCount++] = other.id + MOVE;
    other.movedFrom = true;  // Don't zero id — keep it for dtor identification.
  }
  EventLoggerNonNiche& operator=(EventLoggerNonNiche&& other) noexcept {
    int oldId = id;
    bool oldMovedFrom = movedFrom;
    id = other.id;
    movedFrom = other.movedFrom;
    other.movedFrom = true;
    if (id != 0) events[eventCount++] = id + ASSIGN;
    if (oldMovedFrom) {
      events[eventCount++] = -(oldId + ASSIGN + MOVE);
    } else if (oldId != 0) {
      events[eventCount++] = -(oldId + ASSIGN);
    }
    return *this;
  }
  KJ_DISALLOW_COPY(EventLoggerNonNiche);

  ~EventLoggerNonNiche() {
    if (movedFrom) {
      events[eventCount++] = -(id + MOVE);
    } else if (id != 0) {
      events[eventCount++] = -id;
    }
  }
};

int EventLoggerNonNiche::events[40] = {};
int EventLoggerNonNiche::eventCount = 0;

}  // namespace

template <>
struct MaybeTraits<EventLoggerNonNiche> {
};

namespace {

// ===========================================================================
// Delegation tests: types with move-assignment operators
//
// When both source and destination are valueful, Maybe delegates to T's own
// assignment operator. emplace() does NOT delegate — it always destroys the
// old value BEFORE constructing the new one.
//
// Event encoding (see EventLoggerNiche/NonNiche comments for details):
//   +id            = explicit construction
//   +(id + MOVE)   = move construction from value with this id
//   +(id + ASSIGN) = move-assigned: new value installed
//   -(id + ASSIGN) = move-assigned: old value disposed
//   -id            = destruction of live value
//   -(id + MOVE)   = destruction of moved-from value (non-niche only)
// ===========================================================================

KJ_TEST("Maybe emplace: old value destroyed BEFORE new constructed (niche)") {
  EventLoggerNiche::eventCount = 0;

  Maybe<EventLoggerNiche> m;
  m.emplace(1);
  EventLoggerNiche::eventCount = 0;

  // emplace(2): no delegation.
  //   ptr.emplace(2) → destroy old T(1) → logs -1, then construct T(2) → logs 2
  m.emplace(2);
  KJ_ASSERT(EventLoggerNiche::eventCount == 2);
  KJ_EXPECT(EventLoggerNiche::events[0] == -1, "expected dtor:1");
  KJ_EXPECT(EventLoggerNiche::events[1] == 2,  "expected ctor:2");
}

KJ_TEST("Maybe emplace: old value destroyed BEFORE new constructed (non-niche)") {
  EventLoggerNonNiche::eventCount = 0;

  Maybe<EventLoggerNonNiche> m;
  m.emplace(1);
  EventLoggerNonNiche::eventCount = 0;

  // emplace(2): no delegation.
  //   ptr.emplace(2) → destroy old T(1) → logs -1, then construct T(2) → logs 2
  m.emplace(2);
  KJ_ASSERT(EventLoggerNonNiche::eventCount == 2);
  KJ_EXPECT(EventLoggerNonNiche::events[0] == -1, "expected dtor:1");
  KJ_EXPECT(EventLoggerNonNiche::events[1] == 2,  "expected ctor:2");
}

KJ_TEST("Maybe operator=(T&&): delegates to T's move-assignment (niche)") {
  EventLoggerNiche::eventCount = 0;

  Maybe<EventLoggerNiche> m;
  m.emplace(1);
  EventLoggerNiche::eventCount = 0;

  // m = EventLoggerNiche(2):
  //   temporary ctor(2)                         → logs 2
  //   *ptr = kj::mv(temp) → T's move-assign    → logs +(2 + ASSIGN), -(1 + ASSIGN)
  //   temp dtor: temp.id=0                      → silent (niche sentinel)
  m = EventLoggerNiche(2);
  KJ_ASSERT(EventLoggerNiche::eventCount == 3);
  KJ_EXPECT(EventLoggerNiche::events[0] == 2,              "expected temp ctor:2");
  KJ_EXPECT(EventLoggerNiche::events[1] == 2 + ASSIGN,     "expected install new:2");
  KJ_EXPECT(EventLoggerNiche::events[2] == -(1 + ASSIGN),  "expected dispose old:1");
  KJ_IF_SOME(val, m) {
    KJ_EXPECT(val.id == 2, val.id);
  } else {
    KJ_FAIL_EXPECT("expected Maybe to contain a value");
  }
}

KJ_TEST("Maybe operator=(T&&): delegates to T's move-assignment (non-niche)") {
  EventLoggerNonNiche::eventCount = 0;

  Maybe<EventLoggerNonNiche> m;
  m.emplace(1);
  EventLoggerNonNiche::eventCount = 0;

  // m = EventLoggerNonNiche(2):
  //   temporary ctor(2)                         → logs 2
  //   *ptr = kj::mv(temp) → T's move-assign    → logs +(2 + ASSIGN), -(1 + ASSIGN)
  //   temp dtor: movedFrom=true                 → logs -(2 + MOVE)
  m = EventLoggerNonNiche(2);
  KJ_ASSERT(EventLoggerNonNiche::eventCount == 4);
  KJ_EXPECT(EventLoggerNonNiche::events[0] == 2,              "expected temp ctor:2");
  KJ_EXPECT(EventLoggerNonNiche::events[1] == 2 + ASSIGN,     "expected install new:2");
  KJ_EXPECT(EventLoggerNonNiche::events[2] == -(1 + ASSIGN),  "expected dispose old:1");
  KJ_EXPECT(EventLoggerNonNiche::events[3] == -(2 + MOVE),    "expected temp moved-from dtor");
  KJ_IF_SOME(val, m) {
    KJ_EXPECT(val.id == 2, val.id);
  } else {
    KJ_FAIL_EXPECT("expected Maybe to contain a value");
  }
}

KJ_TEST("Maybe operator=(Maybe&&) with value: delegates to T's move-assignment (niche)") {
  EventLoggerNiche::eventCount = 0;

  Maybe<EventLoggerNiche> m;
  m.emplace(1);
  Maybe<EventLoggerNiche> other;
  other.emplace(2);
  EventLoggerNiche::eventCount = 0;

  // m = kj::mv(other):
  //   KJ_IF_SOME materializes NullableValue temp via move ctor:
  //     ctor(temp.value, kj::mv(other.value))     → logs +(2 + MOVE); other.id=0
  //     other.destroy()                            → dtor id=0 silent, initNone silent
  //   ptr = kj::mv(val) → NullableValue::operator=(T&&):
  //     value = kj::mv(val) → T's move-assign     → logs +(2 + ASSIGN), -(1 + ASSIGN)
  //   temp dtor: val.id=0                          → silent (niche sentinel)
  m = kj::mv(other);
  KJ_ASSERT(EventLoggerNiche::eventCount == 3);
  KJ_EXPECT(EventLoggerNiche::events[0] == 2 + MOVE,       "expected move other→temp");
  KJ_EXPECT(EventLoggerNiche::events[1] == 2 + ASSIGN,     "expected install new:2");
  KJ_EXPECT(EventLoggerNiche::events[2] == -(1 + ASSIGN),  "expected dispose old:1");
  KJ_IF_SOME(val, m) {
    KJ_EXPECT(val.id == 2, val.id);
  } else {
    KJ_FAIL_EXPECT("expected Maybe to contain a value");
  }
}

KJ_TEST("Maybe operator=(Maybe&&) with value: delegates to T's move-assignment (non-niche)") {
  EventLoggerNonNiche::eventCount = 0;

  Maybe<EventLoggerNonNiche> m;
  m.emplace(1);
  Maybe<EventLoggerNonNiche> other;
  other.emplace(2);
  EventLoggerNonNiche::eventCount = 0;

  // m = kj::mv(other):
  //   KJ_IF_SOME materializes NullableValue temp via move ctor:
  //     ctor(temp.value, kj::mv(other.value))     → logs +(2 + MOVE)
  //     other.isSet = false; dtor(other.value)     → logs -(2 + MOVE) (moved-from dtor)
  //   ptr = kj::mv(val) → NullableValue::operator=(T&&):
  //     value = kj::mv(val) → T's move-assign     → logs +(2 + ASSIGN), -(1 + ASSIGN)
  //   temp dtor: val movedFrom=true                → logs -(2 + MOVE)
  m = kj::mv(other);
  KJ_ASSERT(EventLoggerNonNiche::eventCount == 5);
  KJ_EXPECT(EventLoggerNonNiche::events[0] == 2 + MOVE,       "expected move other→temp");
  KJ_EXPECT(EventLoggerNonNiche::events[1] == -(2 + MOVE),    "expected other moved-from dtor");
  KJ_EXPECT(EventLoggerNonNiche::events[2] == 2 + ASSIGN,     "expected install new:2");
  KJ_EXPECT(EventLoggerNonNiche::events[3] == -(1 + ASSIGN),  "expected dispose old:1");
  KJ_EXPECT(EventLoggerNonNiche::events[4] == -(2 + MOVE),    "expected temp moved-from dtor");
  KJ_IF_SOME(val, m) {
    KJ_EXPECT(val.id == 2, val.id);
  } else {
    KJ_FAIL_EXPECT("expected Maybe to contain a value");
  }
}

// ===========================================================================
// Fallback tests: types without move-assignment operators
//
// These types have no move-assignment operator, so NullableValue::operator=(U&&) uses the
// fallback overload (destroy + construct via emplace) instead of delegating to T's operator=.
// ===========================================================================

struct NonAssignableNiche {
  // Movable but not move-assignable. Used to test the fallback overload of
  // NullableValue::operator=(U&&), which uses destroy + construct via emplace.
  int id;

  explicit NonAssignableNiche(int id): id(id) {}
  NonAssignableNiche(NonAssignableNiche&& other): id(other.id) {
    other.id = 0;
  }
  KJ_DISALLOW_COPY(NonAssignableNiche);
  ~NonAssignableNiche() = default;

  friend struct ::kj::MaybeTraits<NonAssignableNiche>;
};

}  // namespace

template <>
struct MaybeTraits<NonAssignableNiche> {
  static void initNone(NonAssignableNiche* ptr) noexcept { kj::ctor(*ptr, 0); }
  static bool isNone(const NonAssignableNiche& m) noexcept { return m.id == 0; }
  static constexpr bool noneIsMoveSafe = true;
};

namespace {

struct NonAssignableNonNiche {
  // Movable but not move-assignable, non-niche variant.
  int id;

  explicit NonAssignableNonNiche(int id): id(id) {}
  NonAssignableNonNiche(NonAssignableNonNiche&& other): id(other.id) {
    other.id = 0;
  }
  KJ_DISALLOW_COPY(NonAssignableNonNiche);
  ~NonAssignableNonNiche() = default;
};

KJ_TEST("Maybe operator=(Maybe&&): non-assignable type uses fallback (niche)") {
  // Smoke test: non-move-assignable types fall back to destroy + construct via emplace.
  // The KJ_IF_SOME path materializes a NullableValue temp, then operator=(T&&) fallback
  // creates a sourceTemp and emplaces. Verify the result is correct.
  Maybe<NonAssignableNiche> m;
  m.emplace(1);
  Maybe<NonAssignableNiche> other;
  other.emplace(2);

  m = kj::mv(other);
  KJ_IF_SOME(val, m) {
    KJ_EXPECT(val.id == 2);
  } else {
    KJ_FAIL_EXPECT("expected value");
  }
  KJ_EXPECT(other == kj::none);
}

KJ_TEST("Maybe operator=(Maybe&&): non-assignable type uses fallback (non-niche)") {
  Maybe<NonAssignableNonNiche> m;
  m.emplace(1);
  Maybe<NonAssignableNonNiche> other;
  other.emplace(2);

  m = kj::mv(other);
  KJ_IF_SOME(val, m) {
    KJ_EXPECT(val.id == 2);
  } else {
    KJ_FAIL_EXPECT("expected value");
  }
  KJ_EXPECT(other == kj::none);
}

// ===========================================================================
// Reentrancy tests: Maybe<Own<T>> — old value's destructor observes the Maybe.
// ===========================================================================

struct ReentrantDestructor {
  // A type used inside Own<T> to test reentrant access to Maybe<Own<T>> from the old value's
  // destructor. The destructor reads the owning Maybe and records what it sees.
  int id;
  Maybe<Own<ReentrantDestructor>>* owner;
  int* observedId;  // Written by destructor: the id seen in *owner, or -1 if none.

  ReentrantDestructor(int id,
                      Maybe<Own<ReentrantDestructor>>* owner = nullptr,
                      int* observedId = nullptr)
      : id(id), owner(owner), observedId(observedId) {}

  ~ReentrantDestructor() {
    if (observedId != nullptr && owner != nullptr) {
      KJ_IF_SOME(node, *owner) {
        *observedId = node->id;
      } else {
        *observedId = -1;
      }
    }
  }
};

KJ_TEST("Maybe<Own<T>> operator=(T&&): old value's destructor sees new value") {
  int observedId = 0;
  Maybe<Own<ReentrantDestructor>> m;

  // Create a node whose destructor will check what m contains.
  m = kj::heap<ReentrantDestructor>(1, &m, &observedId);

  // Assign a new value. Maybe delegates to Own's move-assignment, which saves the old pointer,
  // takes the new pointer, then disposes the old. The old node's destructor sees the new value.
  m = kj::heap<ReentrantDestructor>(2);
  KJ_EXPECT(observedId == 2, observedId);
}

KJ_TEST("Maybe<Own<T>> emplace: old value's destructor sees empty Maybe") {
  int observedId = 0;
  Maybe<Own<ReentrantDestructor>> m;

  m = kj::heap<ReentrantDestructor>(1, &m, &observedId);

  // emplace() destroys the old value BEFORE constructing the new one (no deferred destruction).
  // The old node's destructor runs while the Maybe is cleared, so it sees an empty Maybe.
  m.emplace(kj::heap<ReentrantDestructor>(2));
  KJ_EXPECT(observedId == -1, observedId);
}

KJ_TEST("Maybe<Own<T>> operator=(kj::none): old value's destructor sees empty Maybe") {
  int observedId = 0;
  Maybe<Own<ReentrantDestructor>> m;

  m = kj::heap<ReentrantDestructor>(1, &m, &observedId);

  // Clear via kj::none. The old node's destructor sees m as empty.
  m = kj::none;
  KJ_EXPECT(observedId == -1, observedId);
}

KJ_TEST("Maybe<Own<T>> move-assignment from other Maybe: old value's destructor sees new value") {
  int observedId = 0;
  Maybe<Own<ReentrantDestructor>> m;
  Maybe<Own<ReentrantDestructor>> other;

  m = kj::heap<ReentrantDestructor>(1, &m, &observedId);
  other = kj::heap<ReentrantDestructor>(2);

  // KJ_IF_SOME materializes temp via NullableValue move ctor (clears other), then
  // ptr = kj::mv(val) delegates to Own's move-assignment. Own saves old pointer, takes new,
  // disposes old. Old dtor sees the new value.
  m = kj::mv(other);
  KJ_EXPECT(observedId == 2, observedId);
}

// =======================================================================================
// KJ_MAP for Maybe

KJ_TEST("KJ_MAP Maybe<T> lvalue with value") {
  Maybe<int> m = 5;
  Maybe<int> result = KJ_MAP(x, m) -> int { return x + 1; };
  KJ_EXPECT(result != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 6);
}

KJ_TEST("KJ_MAP Maybe<T> lvalue with none") {
  Maybe<int> m = kj::none;
  Maybe<int> result = KJ_MAP(x, m) -> int { return x + 1; };
  KJ_EXPECT(result == kj::none);
}

KJ_TEST("KJ_MAP const Maybe<T> lvalue with value") {
  const Maybe<int> m = 5;
  Maybe<int> result = KJ_MAP(x, m) -> int { return x + 1; };
  KJ_EXPECT(result != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 6);
}

KJ_TEST("KJ_MAP const Maybe<T> lvalue with none") {
  const Maybe<int> m = kj::none;
  Maybe<int> result = KJ_MAP(x, m) -> int { return x + 1; };
  KJ_EXPECT(result == kj::none);
}

KJ_TEST("KJ_MAP rvalue Maybe<T> with value") {
  Maybe<int> result = KJ_MAP(x, Maybe<int>(5)) -> int { return x + 1; };
  KJ_EXPECT(result != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 6);
}

KJ_TEST("KJ_MAP rvalue Maybe<T> with none") {
  Maybe<int> result = KJ_MAP(x, Maybe<int>(kj::none)) -> int { return x + 1; };
  KJ_EXPECT(result == kj::none);
}

KJ_TEST("KJ_MAP lvalue Maybe<T&> with value") {
  int val = 5;
  Maybe<int&> m = val;
  Maybe<int> result = KJ_MAP(x, m) -> int { return x + 1; };
  KJ_EXPECT(result != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 6);
}

KJ_TEST("KJ_MAP lvalue Maybe<T&> with none") {
  Maybe<int&> m = kj::none;
  Maybe<int> result = KJ_MAP(x, m) -> int { return x + 1; };
  KJ_EXPECT(result == kj::none);
}

KJ_TEST("KJ_MAP const lvalue Maybe<T&> with value") {
  int val = 5;
  const Maybe<int&> m = val;
  Maybe<int> result = KJ_MAP(x, m) -> int { return x + 1; };
  KJ_EXPECT(result != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 6);
}

KJ_TEST("KJ_MAP rvalue Maybe<T&> with value") {
  int val = 5;
  Maybe<int> result = KJ_MAP(x, Maybe<int&>(val)) -> int { return x + 1; };
  KJ_EXPECT(result != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 6);
}

KJ_TEST("KJ_MAP Maybe<T> type transformation") {
  // Map from one type to a different type.
  Maybe<int> m = 42;
  Maybe<double> result = KJ_MAP(x, m) -> double { return x * 1.5; };
  KJ_EXPECT(result != kj::none);
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 63.0);
}

KJ_TEST("KJ_MAP Maybe<T> callback not called for none") {
  Maybe<int> m = kj::none;
  bool called = false;
  Maybe<int> result = KJ_MAP(x, m) -> int {
    called = true;
    return x;
  };
  KJ_EXPECT(result == kj::none);
  KJ_EXPECT(!called);
}

KJ_TEST("KJ_MAP Maybe<T> callback called exactly once") {
  Maybe<int> m = 42;
  int callCount = 0;
  Maybe<int> result = KJ_MAP(x, m) -> int {
    ++callCount;
    return x + 1;
  };
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 43);
  KJ_EXPECT(callCount == 1);
}

KJ_TEST("KJ_MAP Maybe<T> lvalue mutation") {
  // The callback receives T& for a non-const lvalue Maybe, so it can mutate the value.
  Maybe<int> m = 10;
  Maybe<int> result = KJ_MAP(x, m) -> int {
    x *= 2;  // mutate the original
    return x + 1;
  };
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 21);
  KJ_EXPECT(KJ_ASSERT_NONNULL(m) == 20);  // original was mutated
}

KJ_TEST("KJ_MAP Maybe<T&> lvalue mutation") {
  // The callback receives T& for Maybe<T&>, so mutations propagate to the referent.
  int val = 10;
  Maybe<int&> m = val;
  Maybe<int> result = KJ_MAP(x, m) -> int {
    x *= 3;
    return x;
  };
  KJ_EXPECT(KJ_ASSERT_NONNULL(result) == 30);
  KJ_EXPECT(val == 30);  // original referent was mutated
}

KJ_TEST("KJ_MAP const Maybe<T> callback not called for none") {
  const Maybe<int> m = kj::none;
  bool called = false;
  Maybe<int> result = KJ_MAP(x, m) -> int {
    called = true;
    return x;
  };
  KJ_EXPECT(result == kj::none);
  KJ_EXPECT(!called);
}

KJ_TEST("KJ_MAP rvalue Maybe<T> callback not called for none") {
  bool called = false;
  Maybe<int> result = KJ_MAP(x, Maybe<int>(kj::none)) -> int {
    called = true;
    return x;
  };
  KJ_EXPECT(result == kj::none);
  KJ_EXPECT(!called);
}

KJ_TEST("KJ_MAP Maybe<T&> callback not called for none") {
  Maybe<int&> m = kj::none;
  bool called = false;
  Maybe<int> result = KJ_MAP(x, m) -> int {
    called = true;
    return x;
  };
  KJ_EXPECT(result == kj::none);
  KJ_EXPECT(!called);
}

}  // namespace
}  // namespace kj
