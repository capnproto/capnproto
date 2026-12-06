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

// Header that should be #included by everyone.
//
// This defines very simple utilities that are widely applicable.

#pragma once

#if defined(__GNUC__) || defined(__clang__)
#define KJ_BEGIN_SYSTEM_HEADER _Pragma("GCC system_header")
#elif defined(_MSC_VER)
#define KJ_BEGIN_SYSTEM_HEADER __pragma(warning(push, 0))
#define KJ_END_SYSTEM_HEADER __pragma(warning(pop))
#endif

#ifndef KJ_BEGIN_SYSTEM_HEADER
#define KJ_BEGIN_SYSTEM_HEADER
#endif

#ifndef KJ_END_SYSTEM_HEADER
#define KJ_END_SYSTEM_HEADER
#endif

#if !defined(KJ_HEADER_WARNINGS) || !KJ_HEADER_WARNINGS
#define KJ_BEGIN_HEADER KJ_BEGIN_SYSTEM_HEADER
#define KJ_END_HEADER KJ_END_SYSTEM_HEADER
#else
#define KJ_BEGIN_HEADER
#define KJ_END_HEADER
#endif

#ifdef __has_cpp_attribute
#define KJ_HAS_CPP_ATTRIBUTE(x) __has_cpp_attribute(x)
#else
#define KJ_HAS_CPP_ATTRIBUTE(x) 0
#endif

#ifdef __has_feature
#define KJ_HAS_COMPILER_FEATURE(x) __has_feature(x)
#else
#define KJ_HAS_COMPILER_FEATURE(x) 0
#endif

KJ_BEGIN_HEADER

#ifndef KJ_NO_COMPILER_CHECK
#if __cplusplus < 202002L && !__CDT_PARSER__
  #error "This code requires C++20. Either your compiler does not support it or it is not enabled."
  #ifdef __GNUC__
    // Compiler claims compatibility with GCC, so presumably supports -std.
    #error "Pass -std=c++23 on the compiler command line to enable C++20."
  #endif
#endif

#ifdef __GNUC__
  #if __clang__
    #if __clang_major__ < 14
      #warning "This library requires at least Clang 14.0."
    #endif
    #if __cplusplus >= 202002L && !(__has_include(<coroutine>) || __has_include(<experimental/coroutine>))
      #warning "Your compiler supports C++20 but your C++ standard library does not.  If your "\
               "system has libc++ installed (as should be the case on e.g. Mac OSX), try adding "\
               "-stdlib=libc++ to your CXXFLAGS."
    #endif
  #elif (__GNUC__ < 14) || (__GNUC__ == 14 && __GNUC_MINOR__ < 3)
    #warning "This library requires at least GCC 14.3 due to https://gcc.gnu.org/bugzilla/show_bug.cgi?id=102051."
  #endif
#elif defined(_MSC_VER)
  #if _MSC_VER < 1930 && !defined(__clang__)
    #error "You need Visual Studio 2022 or better to compile this code."
  #endif
#else
  #warning "I don't recognize your compiler. As of this writing, Clang, GCC, and Visual Studio "\
           "are the only known compilers with enough C++20 support for this library. "\
           "#define KJ_NO_COMPILER_CHECK to make this warning go away."
#endif
#endif

#include <stddef.h>
#include <cstring>
#include <initializer_list>
#include <string.h>

#if _WIN32
// Windows likes to define macros for min() and max(). We just can't deal with this.
// If windows.h was included already, undef these.
#undef min
#undef max
// If windows.h was not included yet, define the macro that prevents min() and max() from being
// defined.
#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#if _MSC_VER < 1920
#include <intrin.h>  // __popcnt
#else
#include <intrin0.h>  // __popcnt
#endif
#endif

// =======================================================================================

namespace kj {

typedef unsigned int uint;
typedef unsigned char byte;

// =======================================================================================
// Common macros, especially for common yet compiler-specific features.

// Detect whether RTTI and exceptions are enabled, assuming they are unless we have specific
// evidence to the contrary.  Clients can always define KJ_NO_RTTI explicitly to override the
// check. As of version 2, exceptions are required, so this produces an error otherwise.

// TODO: Ideally we'd use __cpp_exceptions/__cpp_rtti not being defined as the first pass since
//   that is the standard compliant way. However, it's unclear how to use those macros (or any
//   others) to distinguish between the compiler supporting feature detection and the feature being
//   disabled vs the compiler not supporting feature detection at all.
#if defined(__has_feature)
  #if !defined(KJ_NO_RTTI) && !__has_feature(cxx_rtti)
    #define KJ_NO_RTTI 1
  #endif
  #if !__has_feature(cxx_exceptions)
    #error "KJ requires C++ exceptions, please enable them"
  #endif
#elif defined(__GNUC__)
  #if !defined(KJ_NO_RTTI) && !__GXX_RTTI
    #define KJ_NO_RTTI 1
  #endif
  #if !__EXCEPTIONS
    #error "KJ requires C++ exceptions, please enable them"
  #endif
#elif defined(_MSC_VER)
  #if !defined(KJ_NO_RTTI) && !defined(_CPPRTTI)
    #define KJ_NO_RTTI 1
  #endif
  #if !defined(_CPPUNWIND)
    #error "KJ requires C++ exceptions, please enable them"
  #endif
#endif

#if !defined(KJ_DEBUG) && !defined(KJ_NDEBUG)
// Heuristically decide whether to enable debug mode.  If DEBUG or NDEBUG is defined, use that.
// Otherwise, fall back to checking whether optimization is enabled.
#if defined(DEBUG) || defined(_DEBUG)
#define KJ_DEBUG
#elif defined(NDEBUG)
#define KJ_NDEBUG
#elif __OPTIMIZE__
#define KJ_NDEBUG
#else
#define KJ_DEBUG
#endif
#endif

// KJ_DEBUG_MEMORY == 1 enables checks designed to catch memory usage errors.
#ifndef KJ_DEBUG_MEMORY
#define KJ_DEBUG_MEMORY 0
#endif

#ifndef KJ_ASSERT_ARRAYPTR_COUNTERS
#define KJ_ASSERT_ARRAYPTR_COUNTERS 0
#endif

#define KJ_DISALLOW_COPY(classname) \
  classname(const classname&) = delete; \
  classname& operator=(const classname&) = delete
// Deletes the implicit copy constructor and assignment operator. This inhibits the compiler from
// generating the implicit move constructor and assignment operator for this class, but allows the
// code author to supply them, if they make sense to implement.
//
// This macro should not be your first choice. Instead, prefer using KJ_DISALLOW_COPY_AND_MOVE, and only use
// this macro when you have determined that you must implement move semantics for your type.

#define KJ_DISALLOW_COPY_AND_MOVE(classname) \
  classname(const classname&) = delete; \
  classname& operator=(const classname&) = delete; \
  classname(classname&&) = delete; \
  classname& operator=(classname&&) = delete
// Deletes the implicit copy and move constructors and assignment operators. This is useful in cases
// where the code author wants to provide an additional compile-time guard against subsequent
// maintainers casually adding move operations. This is particularly useful when implementing RAII
// classes that are intended to be completely immobile.

#ifdef __GNUC__
#define KJ_LIKELY(condition) __builtin_expect(condition, true)
#define KJ_UNLIKELY(condition) __builtin_expect(condition, false)
// Branch prediction macros.  Evaluates to the condition given, but also tells the compiler that we
// expect the condition to be true/false enough of the time that it's worth hard-coding branch
// prediction.
#else
#define KJ_LIKELY(condition) (condition)
#define KJ_UNLIKELY(condition) (condition)
#endif

#if defined(KJ_DEBUG) || __NO_INLINE__
#define KJ_ALWAYS_INLINE(...) inline __VA_ARGS__
// Don't force inline in debug mode.
#else
#if defined(_MSC_VER) && !defined(__clang__)
#define KJ_ALWAYS_INLINE(...) __forceinline __VA_ARGS__
#else
#define KJ_ALWAYS_INLINE(...) inline __VA_ARGS__ __attribute__((always_inline))
#endif
// Force a function to always be inlined.  Apply only to the prototype, not to the definition.
#endif

#if defined(_MSC_VER) && !defined(__clang__)
#define KJ_NOINLINE __declspec(noinline)
#else
#define KJ_NOINLINE __attribute__((noinline))
#endif

#if __clang__
#define KJ_NOT_TAIL_CALLED __attribute__((not_tail_called))
#else
#define KJ_NOT_TAIL_CALLED
#endif
// Prevents calls to the function from being compiled as tail calls, so the caller's frame stays on
// the stack. Used by functions that capture a stack trace skipping a fixed number of frames.
// Supported by Clang only.

#ifndef KJ_DISPOSE_ATTR
#define KJ_DISPOSE_ATTR
// Attribute applied to KJ's type-erased object-teardown dispatch helpers: Disposer::dispose(),
// ArrayDisposer::dispose(), and PromiseDisposer::dispose(). By default this expands to nothing, so
// these remain ordinary inlinable functions and existing embedders see no change.
//
// An embedder whose build instantiates these helpers at a very large number of call sites may
// define KJ_DISPOSE_ATTR (typically to KJ_NOINLINE) to force the dispatch out-of-line. Because the
// instantiations are largely identical, the linker can then fold them (e.g. via ICF) into a small
// number of shared copies, substantially reducing code size on teardown paths -- at the cost of a
// non-inlined call per disposal. Defining it does not change the meaning of the program, only
// inlining/codegen.
#endif

#if defined(_MSC_VER) && !__clang__
#define KJ_NORETURN(prototype) __declspec(noreturn) prototype
#define KJ_USED
#define KJ_UNUSED
#define KJ_WARN_UNUSED_RESULT
// TODO(msvc): KJ_WARN_UNUSED_RESULT can use _Check_return_ on MSVC, but it's a prefix, so
//   wrapping the whole prototype is needed. http://msdn.microsoft.com/en-us/library/jj159529.aspx
//   Similarly, KJ_UNUSED could use __pragma(warning(suppress:...)), but again that's a prefix.
#else
#define KJ_NORETURN(prototype) prototype __attribute__((noreturn))
#define KJ_USED __attribute__((used))
#define KJ_UNUSED __attribute__((unused))
#define KJ_WARN_UNUSED_RESULT __attribute__((warn_unused_result))
#endif

#if KJ_HAS_CPP_ATTRIBUTE(clang::lifetimebound)
// If this is generating too many false-positives, the user is responsible for disabling the
// problematic warning at the compiler switch level or by suppressing the place where the
// false-positive is reported through compiler-specific pragmas if available.
#define KJ_LIFETIMEBOUND [[clang::lifetimebound]]
#else
#define KJ_LIFETIMEBOUND
#endif
// Annotation that indicates the returned value is referencing a resource owned by this type (e.g.
// cStr() on a std::string). Unfortunately this lifetime can only be superficial currently & cannot
// track further. For example, there's no way to get `array.asPtr().slice(5, 6))` to warn if the
// last slice exceeds the lifetime of `array`. That's because in the general case `ArrayPtr::slice`
// can't have the lifetime bound annotation since it's not wrong to do something like:
//     ArrayPtr<char> doSomething(ArrayPtr<char> foo) {
//        ...
//        return foo.slice(5, 6);
//     }
// If `ArrayPtr::slice` had a lifetime bound then the compiler would warn about this perfectly
// legitimate method. Really there needs to be 2 more annotations. One to inherit the lifetime bound
// and another to inherit the lifetime bound from a parameter (which really could be the same thing
// by allowing a syntax like `[[clang::lifetimebound(*this)]]`.
// https://clang.llvm.org/docs/AttributeReference.html#lifetimebound

#if KJ_HAS_CPP_ATTRIBUTE(clang::musttail)
#define KJ_MUSTTAIL [[clang::musttail]]
#else
#define KJ_MUSTTAIL
#endif
// Annotation for "return" statements to require that they be compiled as tail calls.
// https://clang.llvm.org/docs/AttributeReference.html#musttail

#if __clang__
#define KJ_UNUSED_MEMBER __attribute__((unused))
// Inhibits "unused" warning for member variables.  Only Clang produces such a warning, while GCC
// complains if the attribute is set on members.
#else
#define KJ_UNUSED_MEMBER
#endif

#if defined(_MSC_VER) && KJ_HAS_CPP_ATTRIBUTE(msvc::no_unique_address)
// MSVC intentionally ignores the standard spelling to preserve ABI compatibility with older
// toolsets. The vendor spelling opts in to empty-member optimization; clang-cl supports it too.
#define KJ_NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
#else
#define KJ_NO_UNIQUE_ADDRESS [[no_unique_address]]
#endif

#if KJ_HAS_COMPILER_FEATURE(thread_sanitizer) || defined(__SANITIZE_THREAD__)
#define KJ_DISABLE_TSAN __attribute__((no_sanitize("thread"), noinline))
#else
#define KJ_DISABLE_TSAN
#endif

#if __clang__
#define KJ_DEPRECATED(reason) \
    __attribute__((deprecated(reason)))
#define KJ_UNAVAILABLE(reason) \
    __attribute__((unavailable(reason)))
#elif __GNUC__
#define KJ_DEPRECATED(reason) \
    __attribute__((deprecated))
#define KJ_UNAVAILABLE(reason) = delete
// If the `unavailable` attribute is not supported, just mark the method deleted, which at least
// makes it a compile-time error to try to call it. Note that on Clang, marking a method deleted
// *and* unavailable unfortunately defeats the purpose of the unavailable annotation, as the
// generic "deleted" error is reported instead.
#else
#define KJ_DEPRECATED(reason)
#define KJ_UNAVAILABLE(reason) = delete
// TODO(msvc): Again, here, MSVC prefers a prefix, __declspec(deprecated).
#endif

#if KJ_TESTING_KJ  // defined in KJ's own unit tests; others should not define this
#undef KJ_DEPRECATED
#define KJ_DEPRECATED(reason)
#endif

namespace _ {  // private

struct PackedSite {
  // Where a check is, packed into one string literal by KJ_PACKED_SITE_: the file, line, condition
  // (empty if none) and the names of the macro's arguments, each followed by a NUL. The failure
  // path passes one pointer rather than four arguments, and since the literal contains no
  // pointers, it doesn't need to be relocated when the program is loaded, unlike a struct of
  // pointers in static storage. All checks but the _AT macros of kj/debug.h use one.
  //
  // KJ_LOG, KJ_EXCEPTION and KJ_CONTEXT pass the file and line separately instead: they have no
  // static struct to replace, and the literal would have its own copy of the file name (as it
  // contains NULs, it isn't merged with `__FILE__`), costing more .rodata than it saves .text.
  const char* text;
};

KJ_NORETURN(void inlineRequireFailure(PackedSite site, const char* message = nullptr));
KJ_NORETURN(void inlineRequireFailure(PackedSite site, const char* message, size_t arg1));
KJ_NORETURN(void inlineRequireFailure(
    PackedSite site, const char* message, size_t arg1, size_t arg2));
KJ_NORETURN(void inlineRequireFailure(
    PackedSite site, const char* message, size_t arg1, size_t arg2, size_t arg3));

KJ_NORETURN(void unreachable());

}  // namespace _ (private)

#define KJ_PACKED_SITE_(condition, macroArgs) \
  (::kj::_::PackedSite { \
    __FILE__ "\0" KJ_STRINGIZE_(__LINE__) "\0" condition "\0" macroArgs })
// The location of a check as a kj::_::PackedSite. `condition` must be a string literal, empty if
// there is none.

#define KJ_STRINGIZE_(...) KJ_STRINGIZE_IMPL_(__VA_ARGS__)
#define KJ_STRINGIZE_IMPL_(...) #__VA_ARGS__
// The text of the arguments after macro expansion, as a string literal, e.g. the line number in
// KJ_PACKED_SITE_. Variadic, so that the arguments may contain commas.

#if _MSC_VER && !defined(__clang__) && (!defined(_MSVC_TRADITIONAL) || _MSVC_TRADITIONAL)
#define KJ_MSVC_TRADITIONAL_CPP 1
#endif

#if !defined(KJ_ENABLE_IREQUIRE)
#define KJ_ENABLE_IREQUIRE 1
#endif

#if !KJ_ENABLE_IREQUIRE
#error "KJ_ENABLE_IREQUIRE=0 is no longer supported: KJ_IREQUIRE checks are always enabled."
#endif
// KJ_IREQUIRE checks used to be enabled only in debug builds or when KJ_ENABLE_IREQUIRE was set.
// They are now always enabled. The KJ_ENABLE_IREQUIRE macro (and the corresponding build flags)
// are kept only for compatibility with existing build configurations; disabling it is an error.

#if KJ_MSVC_TRADITIONAL_CPP
#define KJ_IREQUIRE(condition, ...) \
    if (KJ_LIKELY(condition)); else ::kj::_::inlineRequireFailure( \
        KJ_PACKED_SITE_(#condition, "" #__VA_ARGS__), __VA_ARGS__)
#else
#define KJ_IREQUIRE(condition, ...) \
    if (KJ_LIKELY(condition)); else ::kj::_::inlineRequireFailure( \
        KJ_PACKED_SITE_(#condition, #__VA_ARGS__), ##__VA_ARGS__)
#endif
// Version of KJ_REQUIRE() which is safe to use in headers that are #included by users.  Used to
// check preconditions inside inline methods.  Unlike KJ_REQUIRE(), it does not require including
// debug.h and failures are reported through an out-of-line function to minimize code size.
// Always enabled, regardless of whether the application or libkj is compiled in debug mode.

#define KJ_IASSERT KJ_IREQUIRE

#define KJ_UNREACHABLE ::kj::_::unreachable();
// Put this on code paths that cannot be reached to suppress compiler warnings about missing
// returns.

#if __clang__
#define KJ_CLANG_KNOWS_THIS_IS_UNREACHABLE_BUT_GCC_DOESNT
#else
#define KJ_CLANG_KNOWS_THIS_IS_UNREACHABLE_BUT_GCC_DOESNT KJ_UNREACHABLE
#endif

#if __clang__
#define KJ_KNOWN_UNREACHABLE(code) \
    do { \
      _Pragma("clang diagnostic push") \
      _Pragma("clang diagnostic ignored \"-Wunreachable-code\"") \
      code; \
      _Pragma("clang diagnostic pop") \
    } while (false)
// Suppress "unreachable code" warnings on intentionally unreachable code.
#else
// TODO(someday): Add support for non-clang compilers.
#define KJ_KNOWN_UNREACHABLE(code) do {code;} while(false)
#endif

#if KJ_HAS_CPP_ATTRIBUTE(fallthrough)
#define KJ_FALLTHROUGH [[fallthrough]]
#else
#define KJ_FALLTHROUGH
#endif

// #define KJ_STACK_ARRAY(type, name, size, minStack, maxStack)
//
// Allocate an array, preferably on the stack, unless it is too big.  On GCC this will use
// variable-sized arrays.  For other compilers we could just use a fixed-size array.  `minStack`
// is the stack array size to use if variable-width arrays are not supported.  `maxStack` is the
// maximum stack array size if variable-width arrays *are* supported.
//
// Elements are value-initialized, just like `type array[n]{}`, whether the array ends up on the
// stack or on the heap: trivially-constructible types are zeroed and other types are initialized
// by their default constructors. This makes sure stale memory contents can't leak.
//
// TODO(cleanup): Deprecate this in favor of kj::SmallArray, over in array.h
#define KJ_STACK_ARRAY(type, name, size, minStack, maxStack) \
  KJ_STACK_ARRAY_({}, ::kj::_::valueInitializedHeapArray, type, name, size, minStack, maxStack)

// #define KJ_STACK_ARRAY_UNINITIALIZED(type, name, size, minStack, maxStack)
//
// Like KJ_STACK_ARRAY, but elements are default-initialized, just like `type array[n]`:
// trivially-constructible types are left uninitialized. Only use this in performance-critical code
// where every element is provably written before it is read. The custom-uninitialized-array
// clang-tidy check reports every use, so justify each one with a NOLINT comment:
//
//     // NOLINTNEXTLINE(custom-uninitialized-array): <why this is necessary and safe>
//     KJ_STACK_ARRAY_UNINITIALIZED(byte, buffer, size, 256, 4096);
#define KJ_STACK_ARRAY_UNINITIALIZED(type, name, size, minStack, maxStack) \
  KJ_STACK_ARRAY_(, ::kj::heapArray, type, name, size, minStack, maxStack)

#if __GNUC__ && !__clang__
#define KJ_STACK_ARRAY_(init, heapArrayFunc, type, name, size, minStack, maxStack) \
  size_t name##_size = (size); \
  bool name##_isOnStack = name##_size <= (maxStack); \
  type name##_stack[kj::max(1, name##_isOnStack ? name##_size : 0)] init; \
  ::kj::Array<type> name##_heap = name##_isOnStack ? \
      nullptr : heapArrayFunc<type>(name##_size); \
  ::kj::ArrayPtr<type> name = name##_isOnStack ? \
      kj::arrayPtr(name##_stack, name##_size) : name##_heap
#else
#define KJ_STACK_ARRAY_(init, heapArrayFunc, type, name, size, minStack, maxStack) \
  size_t name##_size = (size); \
  bool name##_isOnStack = name##_size <= (minStack); \
  type name##_stack[minStack] init; \
  ::kj::Array<type> name##_heap = name##_isOnStack ? \
      nullptr : heapArrayFunc<type>(name##_size); \
  ::kj::ArrayPtr<type> name = name##_isOnStack ? \
      kj::arrayPtr(name##_stack, name##_size) : name##_heap
#endif

#define KJ_CONCAT_(x, y) x##y
#define KJ_CONCAT(x, y) KJ_CONCAT_(x, y)
#define KJ_UNIQUE_NAME(prefix) KJ_CONCAT(prefix, __LINE__)
// Create a unique identifier name.  We use concatenate __LINE__ rather than __COUNTER__ so that
// the name can be used multiple times in the same macro.

#if _MSC_VER && !defined(__clang__)

#define KJ_CONSTEXPR(...) __VA_ARGS__
// Use in cases where MSVC barfs on constexpr. A replacement keyword (e.g. "const") can be
// provided, or just leave blank to remove the keyword entirely.
//
// TODO(msvc): Remove this hack once MSVC fully supports constexpr.

#ifndef __restrict__
#define __restrict__ __restrict
// TODO(msvc): Would it be better to define a KJ_RESTRICT macro?
#endif

#pragma warning(disable: 4521 4522)
// This warning complains when there are two copy constructors, one for a const reference and
// one for a non-const reference. It is often quite necessary to do this in wrapper templates,
// therefore this warning is dumb and we disable it.

#pragma warning(disable: 4458)
// Warns when a parameter name shadows a class member. Unfortunately my code does this a lot,
// since I don't use a special name format for members.

#else  // _MSC_VER
#define KJ_CONSTEXPR(...) constexpr
#endif

// =======================================================================================
// Template metaprogramming helpers.

#define KJ_HAS_TRIVIAL_CONSTRUCTOR __is_trivially_constructible
#if __GNUC__ && !__clang__
#define KJ_HAS_NOTHROW_CONSTRUCTOR __has_nothrow_constructor
#define KJ_HAS_TRIVIAL_DESTRUCTOR __has_trivial_destructor
#else
#define KJ_HAS_NOTHROW_CONSTRUCTOR __is_nothrow_constructible
#define KJ_HAS_TRIVIAL_DESTRUCTOR __is_trivially_destructible
#endif

template <typename T> struct NoInfer_ { typedef T Type; };
template <typename T> using NoInfer = typename NoInfer_<T>::Type;
// Use NoInfer<T>::Type in place of T for a template function parameter to prevent inference of
// the type based on the parameter value.

template <typename T> struct RemoveConst_ { typedef T Type; };
template <typename T> struct RemoveConst_<const T> { typedef T Type; };
template <typename T> using RemoveConst = typename RemoveConst_<T>::Type;

template <typename> struct IsLvalueReference_ { static constexpr bool value = false; };
template <typename T> struct IsLvalueReference_<T&> { static constexpr bool value = true; };
template <typename T>
inline constexpr bool isLvalueReference() { return IsLvalueReference_<T>::value; }

template <typename T> struct Decay_ { typedef T Type; };
template <typename T> struct Decay_<T&> { typedef typename Decay_<T>::Type Type; };
template <typename T> struct Decay_<T&&> { typedef typename Decay_<T>::Type Type; };
template <typename T> struct Decay_<T[]> { typedef typename Decay_<T*>::Type Type; };
template <typename T> struct Decay_<const T[]> { typedef typename Decay_<const T*>::Type Type; };
template <typename T, size_t s> struct Decay_<T[s]> { typedef typename Decay_<T*>::Type Type; };
template <typename T, size_t s> struct Decay_<const T[s]> { typedef typename Decay_<const T*>::Type Type; };
template <typename T> struct Decay_<const T> { typedef typename Decay_<T>::Type Type; };
template <typename T> struct Decay_<volatile T> { typedef typename Decay_<T>::Type Type; };
template <typename T> using Decay = typename Decay_<T>::Type;

template <bool b> struct EnableIf_;
template <> struct EnableIf_<true> { typedef void Type; };
template <bool b> using EnableIf = typename EnableIf_<b>::Type;
// Use like:
//
//     template <typename T, typename = EnableIf<isValid<T>()>>
//     void func(T&& t);

template <typename...> struct VoidSfinae_ { using Type = void; };
template <typename... Ts> using VoidSfinae = typename VoidSfinae_<Ts...>::Type;
// Note: VoidSfinae is std::void_t from C++17.

template <typename T>
T instance() noexcept;
// Like std::declval, but doesn't transform T into an rvalue reference.  If you want that, specify
// instance<T&&>().

struct DisallowConstCopy {
  // Inherit from this, or declare a member variable of this type, to prevent the class from being
  // copyable from a const reference -- instead, it will only be copyable from non-const references.
  // This is useful for enforcing transitive constness of contained pointers.
  //
  // For example, say you have a type T which contains a pointer.  T has non-const methods which
  // modify the value at that pointer, but T's const methods are designed to allow reading only.
  // Unfortunately, if T has a regular copy constructor, someone can simply make a copy of T and
  // then use it to modify the pointed-to value.  However, if T inherits DisallowConstCopy, then
  // callers will only be able to copy non-const instances of T.  Ideally, there is some
  // parallel type ImmutableT which is like a version of T that only has const methods, and can
  // be copied from a const T.
  //
  // Note that due to C++ rules about implicit copy constructors and assignment operators, any
  // type that contains or inherits from a type that disallows const copies will also automatically
  // disallow const copies.  Hey, cool, that's exactly what we want.

  DisallowConstCopy() = default;
  DisallowConstCopy(DisallowConstCopy&) = default;
  DisallowConstCopy(DisallowConstCopy&&) = default;
  DisallowConstCopy& operator=(DisallowConstCopy&) = default;
  DisallowConstCopy& operator=(DisallowConstCopy&&) = default;
};

#if _MSC_VER && !defined(__clang__)

#define KJ_CPCAP(obj) obj=::kj::cp(obj)
// TODO(msvc): MSVC refuses to invoke non-const versions of copy constructors in by-value lambda
// captures. Wrap your captured object in this macro to force the compiler to perform a copy.
// Example:
//
//   struct Foo: DisallowConstCopy {};
//   Foo foo;
//   auto lambda = [KJ_CPCAP(foo)] {};

#else

#define KJ_CPCAP(obj) obj
// Clang and gcc both already perform copy capturing correctly with non-const copy constructors.

#endif

template <typename T>
struct DisallowConstCopyIfNotConst: public DisallowConstCopy {
  // Inherit from this when implementing a template that contains a pointer to T and which should
  // enforce transitive constness.  If T is a const type, this has no effect.  Otherwise, it is
  // an alias for DisallowConstCopy.
};

template <typename T>
struct DisallowConstCopyIfNotConst<const T> {};

template <typename T> struct IsConst_ { static constexpr bool value = false; };
template <typename T> struct IsConst_<const T> { static constexpr bool value = true; };
template <typename T> constexpr bool isConst() { return IsConst_<T>::value; }

template <typename T, typename = void>
struct PointerTraits {
  // Specialize for pointer types: non-owning, copyable objects that refer to data owned elsewhere,
  // such as ArrayPtr or Cap'n Proto readers. Rc/Arc store registered pointer types inline (by
  // value) rather than allocating them. Copying must preserve the target and its metadata; copy,
  // move, and destruction must not throw (and must be declared noexcept). Register the trait before
  // instantiating Rc/Arc (i.e. next to the type's first declaration), and define the type
  // completely before instantiating their layout. Specializations should derive from
  // PointerTypeTraits below. Owning handles and raw C++ pointers (T*) are not automatically
  // considered pointer types.
  static constexpr bool isPointer = false;
  static constexpr bool isReadOnly = false;
  // True for pointer types that expose their target read-only, including after being copied.
  // Const copying/access and borrow bookkeeping must obey KJ's const-means-thread-safe contract.
  // This does not make the backing owner or concurrent mutation through other aliases safe.
};

template <bool readOnly>
struct PointerTypeTraits {
  // Base for PointerTraits specializations, e.g.:
  //     template <> struct PointerTraits<MyPtr>: PointerTypeTraits</*readOnly=*/true> {};
  static constexpr bool isPointer = true;
  static constexpr bool isReadOnly = readOnly;
};

template <typename T>
constexpr bool isPointerType() { return PointerTraits<RemoveConst<T>>::isPointer; }

template <typename T> struct EnableIfNotConst_ { typedef T Type; };
template <typename T> struct EnableIfNotConst_<const T>;
template <typename T> using EnableIfNotConst = typename EnableIfNotConst_<T>::Type;

template <typename T> struct EnableIfConst_;
template <typename T> struct EnableIfConst_<const T> { typedef T Type; };
template <typename T> using EnableIfConst = typename EnableIfConst_<T>::Type;

template <typename T> struct RemoveConstOrDisable_ { struct Type; };
template <typename T> struct RemoveConstOrDisable_<const T> { typedef T Type; };
template <typename T> using RemoveConstOrDisable = typename RemoveConstOrDisable_<T>::Type;

template <typename T> struct IsReference_ { static constexpr bool value = false; };
template <typename T> struct IsReference_<T&> { static constexpr bool value = true; };
template <typename T> constexpr bool isReference() { return IsReference_<T>::value; }

template <typename From, typename To>
struct PropagateConst_ { typedef To Type; };
template <typename From, typename To>
struct PropagateConst_<const From, To> { typedef const To Type; };
template <typename From, typename To>
using PropagateConst = typename PropagateConst_<From, To>::Type;

namespace _ {  // private

template <typename T>
T refIfLvalue(T&&);

}  // namespace _ (private)

#define KJ_DECLTYPE_REF(exp) decltype(::kj::_::refIfLvalue(exp))
// Like decltype(exp), but if exp is an lvalue, produces a reference type.
//
//     int i;
//     decltype(i) i1(i);                         // i1 has type int.
//     KJ_DECLTYPE_REF(i + 1) i2(i + 1);          // i2 has type int.
//     KJ_DECLTYPE_REF(i) i3(i);                  // i3 has type int&.
//     KJ_DECLTYPE_REF(kj::mv(i)) i4(kj::mv(i));  // i4 has type int.

template <typename T, typename U> struct IsSameType_ { static constexpr bool value = false; };
template <typename T> struct IsSameType_<T, T> { static constexpr bool value = true; };
template <typename T, typename U> constexpr bool isSameType() { return IsSameType_<T, U>::value; }
template <typename T, typename U> concept SameAs = IsSameType_<T, U>::value;

template <typename T> constexpr bool isIntegral() { return false; }
template <> constexpr bool isIntegral<char>() { return true; }
template <> constexpr bool isIntegral<signed char>() { return true; }
template <> constexpr bool isIntegral<short>() { return true; }
template <> constexpr bool isIntegral<int>() { return true; }
template <> constexpr bool isIntegral<long>() { return true; }
template <> constexpr bool isIntegral<long long>() { return true; }
template <> constexpr bool isIntegral<unsigned char>() { return true; }
template <> constexpr bool isIntegral<unsigned short>() { return true; }
template <> constexpr bool isIntegral<unsigned int>() { return true; }
template <> constexpr bool isIntegral<unsigned long>() { return true; }
template <> constexpr bool isIntegral<unsigned long long>() { return true; }

template <typename T>
struct CanConvert_ {
  static int sfinae(T);
  static char sfinae(...);
};

template <typename T, typename U>
constexpr bool canConvert() {
  return sizeof(CanConvert_<U>::sfinae(instance<T>())) == sizeof(int);
}

#if __GNUC__ && !__clang__ && __GNUC__ < 5
template <typename T>
constexpr bool canMemcpy() {
  // Returns true if T can be copied using memcpy instead of using the copy constructor or
  // assignment operator.

  // GCC 4 does not have __is_trivially_constructible and friends, and there doesn't seem to be
  // any reliable alternative. __has_trivial_copy() and __has_trivial_assign() return the right
  // thing at one point but later on they changed such that a deleted copy constructor was
  // considered "trivial" (apparently technically correct, though useless). So, on GCC 4 we give up
  // and assume we can't memcpy() at all, and must explicitly copy-construct everything.
  return false;
}
#define KJ_ASSERT_CAN_MEMCPY(T)
#else
template <typename T>
constexpr bool canMemcpy() {
  // Returns true if T can be copied using memcpy instead of using the copy constructor or
  // assignment operator.

  return __is_trivially_constructible(T, const T&) && __is_trivially_assignable(T&, const T&);
}
#define KJ_ASSERT_CAN_MEMCPY(T) \
  static_assert(kj::canMemcpy<T>(), "this code expects this type to be memcpy()-able");
#endif

template <typename T>
class Badge {
  // A pattern for marking individual methods such that they can only be called from a specific
  // caller class: Make the method public but give it a parameter of type `Badge<Caller>`. Only
  // `Caller` can construct one, so only `Caller` can call the method.
  //
  //     // We only allow calls from the class `Bar`.
  //     void foo(Badge<Bar>)
  //
  // The call site looks like:
  //
  //     foo({});
  //
  // This pattern also works well for declaring private constructors, but still being able to use
  // them with `kj::heap()`, etc.
  //
  // Idea from: https://awesomekling.github.io/Serenity-C++-patterns-The-Badge/
  //
  // Note that some forms of this idea make the copy constructor private as well, in order to
  // prohibit `Badge<NotMe>(*(Badge<NotMe>*)nullptr)`. However, that would prevent badges from
  // being passed through forwarding functions like `kj::heap()`, which would ruin one of the main
  // use cases for this pattern in KJ. In any case, dereferencing a null pointer is UB; there are
  // plenty of other ways to get access to private members if you're willing to go UB. For one-off
  // debugging purposes, you might as well use `#define private public` at the top of the file.
private:
  Badge() {}
  friend T;
};

// =======================================================================================
// Equivalents to std::move() and std::forward(), since these are very commonly needed and the
// std header <utility> pulls in lots of other stuff.
//
// We use abbreviated names mv and fwd because these helpers (especially mv) are so commonly used
// that the cost of typing more letters outweighs the cost of being slightly harder to understand
// when first encountered.

template<typename T> constexpr T&& mv(T& t) noexcept { return static_cast<T&&>(t); }
template<typename T> constexpr T&& fwd(NoInfer<T>& t) noexcept { return static_cast<T&&>(t); }

template<typename T> constexpr T cp(T& t) noexcept { return T(t); }
template<typename T> constexpr T cp(const T& t) noexcept { return T(t); }
// Useful to force a copy, particularly to pass into a function that expects T&&.

template <typename T>
void swp(T& a, T& b) {
  // Swap two values. Similar to std::swap. Using kj::swap collides with libc++ sources.
  T tmp = kj::mv(a);
  a = kj::mv(b);
  b = kj::mv(tmp);
}

template <typename T, typename U, bool takeT, bool uOK = true> struct ChooseType_;
template <typename T, typename U> struct ChooseType_<T, U, true, true> { typedef T Type; };
template <typename T, typename U> struct ChooseType_<T, U, true, false> { typedef T Type; };
template <typename T, typename U> struct ChooseType_<T, U, false, true> { typedef U Type; };

template <typename T, typename U>
using WiderType = typename ChooseType_<T, U, sizeof(T) >= sizeof(U)>::Type;

template <typename T, typename U>
inline constexpr auto min(T&& a, U&& b) -> WiderType<Decay<T>, Decay<U>> {
  return a < b ? WiderType<Decay<T>, Decay<U>>(a) : WiderType<Decay<T>, Decay<U>>(b);
}

template <typename T, typename U>
inline constexpr auto max(T&& a, U&& b) -> WiderType<Decay<T>, Decay<U>> {
  return a > b ? WiderType<Decay<T>, Decay<U>>(a) : WiderType<Decay<T>, Decay<U>>(b);
}

template <typename T, size_t s>
inline constexpr size_t size(T (&arr)[s]) { return s; }
template <typename T>
inline constexpr size_t size(T&& arr) { return arr.size(); }
// Returns the size of the parameter, whether the parameter is a regular C array or a container
// with a `.size()` method.

class MaxValue_ {
private:
  template <typename T>
  inline constexpr T maxSigned() const {
    return (1ull << (sizeof(T) * 8 - 1)) - 1;
  }
  template <typename T>
  inline constexpr T maxUnsigned() const {
    return ~static_cast<T>(0u);
  }

public:
#define _kJ_HANDLE_TYPE(T) \
  inline constexpr operator   signed T() const { return MaxValue_::maxSigned  <  signed T>(); } \
  inline constexpr operator unsigned T() const { return MaxValue_::maxUnsigned<unsigned T>(); }
  _kJ_HANDLE_TYPE(char)
  _kJ_HANDLE_TYPE(short)
  _kJ_HANDLE_TYPE(int)
  _kJ_HANDLE_TYPE(long)
  _kJ_HANDLE_TYPE(long long)
#undef _kJ_HANDLE_TYPE

  inline constexpr operator char() const {
    // `char` is different from both `signed char` and `unsigned char`, and may be signed or
    // unsigned on different platforms.  Ugh.
    return char(-1) < 0 ? MaxValue_::maxSigned<char>()
                        : MaxValue_::maxUnsigned<char>();
  }
};

class MinValue_ {
private:
  template <typename T>
  inline constexpr T minSigned() const {
    return 1ull << (sizeof(T) * 8 - 1);
  }
  template <typename T>
  inline constexpr T minUnsigned() const {
    return 0u;
  }

public:
#define _kJ_HANDLE_TYPE(T) \
  inline constexpr operator   signed T() const { return MinValue_::minSigned  <  signed T>(); } \
  inline constexpr operator unsigned T() const { return MinValue_::minUnsigned<unsigned T>(); }
  _kJ_HANDLE_TYPE(char)
  _kJ_HANDLE_TYPE(short)
  _kJ_HANDLE_TYPE(int)
  _kJ_HANDLE_TYPE(long)
  _kJ_HANDLE_TYPE(long long)
#undef _kJ_HANDLE_TYPE

  inline constexpr operator char() const {
    // `char` is different from both `signed char` and `unsigned char`, and may be signed or
    // unsigned on different platforms.  Ugh.
    return char(-1) < 0 ? MinValue_::minSigned<char>()
                        : MinValue_::minUnsigned<char>();
  }
};

static KJ_CONSTEXPR(const) MaxValue_ maxValue = MaxValue_();
// A special constant which, when cast to an integer type, takes on the maximum possible value of
// that type.  This is useful to use as e.g. a parameter to a function because it will be robust
// in the face of changes to the parameter's type.

static KJ_CONSTEXPR(const) MinValue_ minValue = MinValue_();
// A special constant which, when cast to an integer type, takes on the minimum possible value
// of that type.  This is useful to use as e.g. a parameter to a function because it will be robust
// in the face of changes to the parameter's type.

template <typename T>
inline bool operator==(T t, MaxValue_) { return t == Decay<T>(maxValue); }
template <typename T>
inline bool operator==(T t, MinValue_) { return t == Decay<T>(minValue); }

template <uint bits>
inline constexpr unsigned long long maxValueForBits() {
  // Get the maximum integer representable in the given number of bits.

  // 1ull << 64 is unfortunately undefined.
  return (bits == 64 ? 0 : (1ull << bits)) - 1;
}

struct ThrowOverflow {
  // Functor which throws an exception complaining about integer overflow. Usually this is used
  // with the interfaces in units.h, but is defined here because Cap'n Proto wants to avoid
  // including units.h when not using CAPNP_DEBUG_TYPES.
  [[noreturn]] void operator()() const;
};

#if __GNUC__ || __clang__ || _MSC_VER
inline constexpr float inf() { return __builtin_huge_valf(); }
inline constexpr float nan() { return __builtin_nanf(""); }

#else
#error "Not sure how to support your compiler."
#endif

inline constexpr bool isNaN(float f) { return f != f; }
inline constexpr bool isNaN(double f) { return f != f; }

inline int popCount(unsigned int x) {
#if defined(_MSC_VER) && !defined(__clang__)
  return __popcnt(x);
  // Note: __popcnt returns unsigned int, but the value is clearly guaranteed to fit into an int
#else
  return __builtin_popcount(x);
#endif
}

// =======================================================================================
// Useful fake containers

template <typename T>
class Range {
public:
  inline constexpr Range(const T& begin, const T& end): begin_(begin), end_(end) {}
  inline explicit constexpr Range(const T& end): begin_(0), end_(end) {}

  class Iterator {
  public:
    Iterator() = default;
    inline Iterator(const T& value): value(value) {}

    inline const T&  operator* () const { return value; }
    inline const T&  operator[](size_t index) const { return value + index; }
    inline Iterator& operator++() { ++value; return *this; }
    inline Iterator  operator++(int) { return Iterator(value++); }
    inline Iterator& operator--() { --value; return *this; }
    inline Iterator  operator--(int) { return Iterator(value--); }
    inline Iterator& operator+=(ptrdiff_t amount) { value += amount; return *this; }
    inline Iterator& operator-=(ptrdiff_t amount) { value -= amount; return *this; }
    inline Iterator  operator+ (ptrdiff_t amount) const { return Iterator(value + amount); }
    inline Iterator  operator- (ptrdiff_t amount) const { return Iterator(value - amount); }
    inline ptrdiff_t operator- (const Iterator& other) const { return value - other.value; }

    inline bool operator==(const Iterator& other) const = default;
    inline bool operator<=(const Iterator& other) const = default;
    inline bool operator>=(const Iterator& other) const = default;
    inline bool operator< (const Iterator& other) const = default;
    inline bool operator> (const Iterator& other) const = default;

  private:
    T value;
  };

  inline Iterator begin() const { return Iterator(begin_); }
  inline Iterator end() const { return Iterator(end_); }

  inline auto size() const -> decltype(instance<T>() - instance<T>()) { return end_ - begin_; }

private:
  T begin_;
  T end_;
};

template <typename T, typename U>
inline constexpr Range<WiderType<Decay<T>, Decay<U>>> range(T begin, U end) {
  return Range<WiderType<Decay<T>, Decay<U>>>(begin, end);
}

template <typename T>
inline constexpr Range<Decay<T>> range(T begin, T end) { return Range<Decay<T>>(begin, end); }
// Returns a fake iterable container containing all values of T from `begin` (inclusive) to `end`
// (exclusive).  Example:
//
//     // Prints 1, 2, 3, 4, 5, 6, 7, 8, 9.
//     for (int i: kj::range(1, 10)) { print(i); }

template <typename T>
inline constexpr Range<Decay<T>> zeroTo(T end) { return Range<Decay<T>>(end); }
// Returns a fake iterable container containing all values of T from zero (inclusive) to `end`
// (exclusive).  Example:
//
//     // Prints 0, 1, 2, 3, 4, 5, 6, 7, 8, 9.
//     for (int i: kj::zeroTo(10)) { print(i); }

template <typename T>
inline constexpr Range<size_t> indices(T&& container) {
  // Shortcut for iterating over the indices of a container:
  //
  //     for (size_t i: kj::indices(myArray)) { handle(myArray[i]); }

  return range<size_t>(0, kj::size(container));
}

template <typename T>
class Repeat {
public:
  inline constexpr Repeat(const T& value, size_t count): value(value), count(count) {}

  class Iterator {
  public:
    Iterator() = default;
    inline Iterator(const T& value, size_t index): value(value), index(index) {}

    inline const T&  operator* () const { return value; }
    inline const T&  operator[](ptrdiff_t index) const { return value; }
    inline Iterator& operator++() { ++index; return *this; }
    inline Iterator  operator++(int) { return Iterator(value, index++); }
    inline Iterator& operator--() { --index; return *this; }
    inline Iterator  operator--(int) { return Iterator(value, index--); }
    inline Iterator& operator+=(ptrdiff_t amount) { index += amount; return *this; }
    inline Iterator& operator-=(ptrdiff_t amount) { index -= amount; return *this; }
    inline Iterator  operator+ (ptrdiff_t amount) const { return Iterator(value, index + amount); }
    inline Iterator  operator- (ptrdiff_t amount) const { return Iterator(value, index - amount); }
    inline ptrdiff_t operator- (const Iterator& other) const { return index - other.index; }

    inline bool operator==(const Iterator& other) const { return index == other.index; }
    inline bool operator<=(const Iterator& other) const { return index <= other.index; }
    inline bool operator>=(const Iterator& other) const { return index >= other.index; }
    inline bool operator< (const Iterator& other) const { return index <  other.index; }
    inline bool operator> (const Iterator& other) const { return index >  other.index; }

  private:
    T value;
    size_t index;
  };

  inline Iterator begin() const { return Iterator(value, 0); }
  inline Iterator end() const { return Iterator(value, count); }

  inline size_t size() const { return count; }
  inline const T& operator[](ptrdiff_t) const { return value; }

private:
  T value;
  size_t count;
};

template <typename T>
inline constexpr Repeat<Decay<T>> repeat(T&& value, size_t count) {
  // Returns a fake iterable which contains `count` repeats of `value`.  Useful for e.g. creating
  // a bunch of spaces:  `kj::repeat(' ', indent * 2)`

  return Repeat<Decay<T>>(value, count);
}

template <typename Inner, class Mapping>
class MappedIterator: private Mapping {
  // An iterator that wraps some other iterator and maps the values through a mapping function.
  // The type `Mapping` must define a method `map()` which performs this mapping.

public:
  template <typename... Params>
  MappedIterator(Inner inner, Params&&... params)
      : Mapping(kj::fwd<Params>(params)...), inner(inner) {}

  inline auto operator->() const { return &Mapping::map(*inner); }
  inline decltype(auto) operator* () const { return Mapping::map(*inner); }
  inline decltype(auto) operator[](size_t index) const { return Mapping::map(inner[index]); }
  inline MappedIterator& operator++() { ++inner; return *this; }
  inline MappedIterator  operator++(int) { return MappedIterator(inner++, *this); }
  inline MappedIterator& operator--() { --inner; return *this; }
  inline MappedIterator  operator--(int) { return MappedIterator(inner--, *this); }
  inline MappedIterator& operator+=(ptrdiff_t amount) { inner += amount; return *this; }
  inline MappedIterator& operator-=(ptrdiff_t amount) { inner -= amount; return *this; }
  inline MappedIterator  operator+ (ptrdiff_t amount) const {
    return MappedIterator(inner + amount, *this);
  }
  inline MappedIterator  operator- (ptrdiff_t amount) const {
    return MappedIterator(inner - amount, *this);
  }
  inline ptrdiff_t operator- (const MappedIterator& other) const { return inner - other.inner; }

  inline bool operator==(const MappedIterator& other) const { return inner == other.inner; }
  inline bool operator<=(const MappedIterator& other) const { return inner <= other.inner; }
  inline bool operator>=(const MappedIterator& other) const { return inner >= other.inner; }
  inline bool operator< (const MappedIterator& other) const { return inner <  other.inner; }
  inline bool operator> (const MappedIterator& other) const { return inner >  other.inner; }

private:
  Inner inner;
};

template <typename Inner, typename Mapping>
class MappedIterable: private Mapping {
  // An iterable that wraps some other iterable and maps the values through a mapping function.
  // The type `Mapping` must define a method `map()` which performs this mapping.

public:
  template <typename... Params>
  MappedIterable(Inner inner, Params&&... params)
      : Mapping(kj::fwd<Params>(params)...), inner(inner) {}

  typedef Decay<decltype(instance<Inner>().begin())> InnerIterator;
  typedef MappedIterator<InnerIterator, Mapping> Iterator;
  typedef Decay<decltype(instance<const Inner>().begin())> InnerConstIterator;
  typedef MappedIterator<InnerConstIterator, Mapping> ConstIterator;

  inline Iterator begin() { return { inner.begin(), (Mapping&)*this }; }
  inline Iterator end() { return { inner.end(), (Mapping&)*this }; }
  inline ConstIterator begin() const { return { inner.begin(), (const Mapping&)*this }; }
  inline ConstIterator end() const { return { inner.end(), (const Mapping&)*this }; }

private:
  Inner inner;
};

// =======================================================================================
// Manually invoking constructors and destructors
//
// ctor(x, ...) and dtor(x) invoke x's constructor or destructor, respectively.

// We want placement new, but we don't want to #include <new>.  operator new cannot be defined in
// a namespace, and defining it globally conflicts with the definition in <new>.  So we have to
// define a dummy type and an operator new that uses it.  The dummy type is intentionally passed
// as the last parameter so clang and GCC ABI calling conventions for empty struct struct parameters
// are compatible, and there are not segfaults trying to call clang operator new/delete from GCC or
// vice versa.

namespace _ {  // private
struct PlacementNew {};
}  // namespace _ (private)
} // namespace kj

inline void* operator new(size_t, void* __p, kj::_::PlacementNew) noexcept {
  return __p;
}

inline void operator delete(void*, void* __p, kj::_::PlacementNew) noexcept {}

namespace kj {

template <typename T, typename... Params>
inline void ctor(T& location, Params&&... params) {
  new (&location, _::PlacementNew()) T(kj::fwd<Params>(params)...);
}

template <typename T>
inline void dtor(T& location) {
  location.~T();
}

// =======================================================================================
// Maybe
//
// Use in cases where you want to indicate that a value may be null.  Using Maybe<T&> instead of T*
// forces the caller to handle the null case in order to satisfy the compiler, thus reliably
// preventing null pointer dereferences at runtime.
//
// Maybe<T> can be implicitly constructed from T and from kj::none.
// To read the value of a Maybe<T>, do:
//
//    KJ_IF_SOME(value, someFuncReturningMaybe()) {
//      doSomething(value);
//    } else {
//      maybeWasNone();
//    }
//
// KJ_IF_SOME's first parameter is a variable name which will be defined within the following
// block.  The variable will be a reference to the Maybe's value.  If the KJ_IF_SOME appears
// on the 64th line of the source file, then the name cannot be `w`, because Microsoft.
//
// Note that Maybe<T&> actually just wraps a pointer, whereas Maybe<T> wraps a T and a boolean
// indicating nullness.

template <typename T>
class Maybe;

// =======================================================================================
// MaybeTraits: Customization point for Maybe<T> behavior
//
// MaybeTraits controls three aspects of Maybe<T>:
//
// 1. NICHE OPTIMIZATION: When initNone/isNone are defined, Maybe<T> stores T directly
//    without a separate bool flag, using a special "none" state of T (e.g., nullptr for Own<T>).
//    This reduces sizeof(Maybe<Own<T>>) from 24 to 16 bytes. Both functions must be defined
//    together, or neither.
//
// 2. CONVERTING CONSTRUCTOR/ASSIGNMENT: When convertingConstructor is true, Maybe<T> has a
//    converting constructor Maybe<T>(U&&) and assignment operator operator=(U&&) that accept
//    types U convertible to T. When false or not defined (default), these do not exist at all.
//    See the detailed discussion in struct MaybeTraits below.
//
// 3. REFERENCE CONVERSION: When dereferencingConversion is true, Maybe<T> can implicitly
//    convert to Maybe<U&> when *T returns a reference convertible to U&. This is useful for
//    smart pointer types like Own<T>.
//
// WARNING: kj-rs (the Rust bindings for KJ) has its own knowledge of Maybe<T> memory layout
// for interoperability with Rust. As of this writing, kj-rs supports Maybe<T&> and Maybe<Own<T>>
// niche-optimized types, but not others (e.g. Maybe<Rc<T>> and Maybe<Arc<T>> are niche-optimized
// here but not yet known to kj-rs). When adding niche optimization for a new type, you may need to
// add corresponding support in kj-rs.
//
// To customize MaybeTraits for your type, specialize it in the same header where your type is
// defined (after the type definition). See memory.h for an example (MaybeTraits<Own<T, D>>).

template <typename T>
struct MaybeTraits {
  // Default traits: no niche optimization, no converting constructor, no ref conversion.
  //
  // NICHE OPTIMIZATION: To enable, define all of the following:
  //   static void initNone(T* ptr) noexcept;  // Use kj::ctor() to initialize a "none" value
  //   static bool isNone(const T& value) noexcept;  // Returns true if value represents "none"
  //   static constexpr bool noneIsMoveSafe = ...;  // true if T's move ctor can be called on none
  // If any is defined, all must be defined or you'll get a compile error.
  //
  // Note that if your type's "none constructor" is private, you won't be able to use kj::ctor() in
  // your implementation of initNone(), but will have to use placement new directly.
  //
  // IMPORTANT: Both functions MUST be noexcept. This is required for exception safety in
  // Maybe's assignment operators - if a constructor throws, we need to be able to safely
  // leave the Maybe in the none state.
  //
  // IMPORTANT: The none value must not require destruction. Maybe will NEVER call T's destructor
  // on a none value. This allows T's destructor to assume it is always destroying a valid
  // (non-none) value, simplifying the implementation of RAII types. For example, a guard type
  // that stores a pointer and calls ptr->exit() in its destructor can use nullptr as its none
  // state without checking for null in the destructor.
  //
  // Choosing a none value: If your type T has a moved-from state which is practically
  // unusable (supporting only destruction and assignment), then that state is likely a
  // good candidate for being the none value. Ideally, the chosen state would not be constructible
  // by the type's public API, though this is up to your judgment. See Own<T> as an example, which
  // uses nullptr as its moved-from / none state.
  //
  // Beware that not all moved-from states are appropriate none values. Consider kj::Vector,
  // which becomes empty when moved from but remains fully usable. An empty vector inside
  // Maybe<kj::Vector> should probably NOT be considered a none Maybe - it should be a Maybe
  // containing a value that happens to be an empty vector. The same is generally true of most
  // container types.
  //
  // CONVERTING CONSTRUCTOR/ASSIGNMENT: To enable Maybe<T>(U&&) and operator=(U&&) for types U
  // convertible to T, define:
  //   static constexpr bool convertingConstructor = true;
  // The constructor will be implicit when U→T is implicit, explicit when U→T is explicit.
  // The assignment operator only accepts U when U→T is implicit.
  // By default (when not defined), these do not exist.
  //
  // Understanding when this is needed:
  //
  // C++ only allows one user-defined conversion in an implicit conversion sequence. Without
  // the converting constructor, `Maybe<T> m = u;` requires two user-defined conversions
  // (U→T, then T→Maybe<T>), so it fails. However, brace initialization `Maybe<T> m = {u};`
  // works because list-initialization has special rules: the U→T conversion happens "inside"
  // the list-init when initializing the Maybe(T&&) parameter, not as a separate conversion.
  //
  // The converting constructor Maybe<T>(U&&) provides a single user-defined conversion path
  // (U→Maybe<T>), enabling `Maybe<T> m = u;` without braces. This is needed for code patterns
  // like `return ownDerived;` from a function returning `Maybe<Own<Base>>`.
  //
  // Why opt-in? If the converting constructor exists and is implicit, it can cause ambiguity
  // in overload resolution. For example, given:
  //   void f(Maybe<StringPtr>);
  //   void f(Maybe<ArrayPtr<const char>>);
  // A call `f(myStringPtr)` becomes ambiguous, since StringPtr can implicitly convert to both
  // Maybe<StringPtr> (identity + wrap) and Maybe<ArrayPtr> (via the converting constructor).
  //
  // Therefore, types must explicitly opt in. Own<T> opts in because returning Own<Derived>
  // from functions returning Maybe<Own<Base>> is common and would otherwise require braces.
  //
  // REFERENCE CONVERSION: To enable Maybe<T> -> Maybe<U&> conversion (where *T returns U&),
  // define:
  //   static constexpr bool dereferencingConversion = true;
  // The conversion will work for any U& that *T can convert to. For example, if T is Own<X>,
  // then *T returns X&, which can convert to Base& if X derives from Base.
  // This also handles const: if Maybe<T> is const, it converts to Maybe<const U&>.
};

namespace _ {  // private

// Helpers to detect which MaybeTraits functions are defined.
// Note: initNone and isNone must be noexcept for exception safety in NullableValue.

template <typename T>
concept HasNicheInitNone = requires(T* ptr) {
  { MaybeTraits<T>::initNone(ptr) } noexcept;
};
template <typename T>
concept HasNicheIsNone = requires(const T& v) {
  { MaybeTraits<T>::isNone(v) } noexcept -> SameAs<bool>;
};

template <typename T>
concept HasNicheNoneIsMoveSafe =
    requires { { MaybeTraits<T>::noneIsMoveSafe } -> SameAs<const bool&>; };

template <typename T>
concept HasAnyNicheMember = HasNicheInitNone<T> || HasNicheIsNone<T> || HasNicheNoneIsMoveSafe<T>;
template <typename T>
concept HasAllNicheMembers = HasNicheInitNone<T> && HasNicheIsNone<T> && HasNicheNoneIsMoveSafe<T>;

template <typename T>
concept HasConvertingConstructorFlag =
    requires { { MaybeTraits<T>::convertingConstructor } -> SameAs<const bool&>; } &&
    MaybeTraits<T>::convertingConstructor;
// Concept: MaybeTraits<T>::convertingConstructor exists and is true

template <typename T>
concept HasDereferencingConversionFlag =
    requires { { MaybeTraits<T>::dereferencingConversion } -> SameAs<const bool&>; } &&
    MaybeTraits<T>::dereferencingConversion;
// Concept: MaybeTraits<T>::dereferencingConversion exists and is true

template <typename T>
concept NoneIsMoveSafe = HasNicheNoneIsMoveSafe<T> && MaybeTraits<T>::noneIsMoveSafe;
// Concept: MaybeTraits<T>::noneIsMoveSafe exists and is true.
// When true, T's move constructor can safely be called on a value in the "none" state
// (as defined by MaybeTraits<T>::isNone). This allows NullableValue's move constructor
// to unconditionally move, avoiding branches (which are phi-nodes preventing
// further optimizations).

template <typename T, typename U>
concept DerefConvertsTo = HasDereferencingConversionFlag<T> && requires(T& t) {
  requires canConvert<decltype(*t), U&>();
};
// Concept: *T returns something convertible to U&, and dereferencingConversion is enabled

template <typename T, typename U>
concept AssignableFrom = requires(T& a, U&& b) { a = kj::fwd<U>(b); };
// Concept: T has an assignment operator that accepts U&&.

template <typename T, typename U>
concept ConstructibleFrom = __is_constructible(T, U);
// Concept: T can be direct-initialized from U&&, i.e. `T t(kj::fwd<U>(u));` is well-formed.

template <typename T, typename U>
concept ImplicitlyConstructibleFrom = requires(U&& u) {
  { CanConvert_<T>::sfinae(kj::fwd<U>(u)) } -> SameAs<int>;
};
// Concept: U&& implicitly converts to T, excluding explicit constructors and conversion operators.

template <typename T, typename U>
concept NoThrowConstructibleFrom = ConstructibleFrom<T, U> && requires(U&& u) {
  requires noexcept(new ((void*)nullptr, _::PlacementNew()) T(kj::fwd<U>(u)));
};
// Concept: T has a noexcept constructor that accepts U&&.

}  // namespace _ (private)

template <typename T, typename U = T>
constexpr bool isNoThrowMoveConstructible() {
  // like std::is_nothrow_move_constructible but that ignores noexcept(false) destructors
  if constexpr (isReference<T>()) return true;
  else return _::NoThrowConstructibleFrom<T, U>;
}

namespace _ {  // private

template <typename T>
T implicitlyConvert(T value) noexcept;
// Declared only. A call in an unevaluated operand performs exactly the implicit conversion of its
// argument to T.

template <typename T, typename U>
concept ProjectsToPointer = ImplicitlyConstructibleFrom<T, U> ||
    requires(U&& u) { { kj::fwd<U>(u).operator T() } -> SameAs<T>; };
// Concept: U&& converts to the pointer type T either implicitly or through an explicit conversion
// operator of U. Other direct-initializations may convert U to an intermediate temporary and
// construct T from that, leaving T pointing at an object that dies with the conversion.

template <typename T, typename U>
constexpr bool isNoThrowProjectionToPointer() {
  if constexpr (ImplicitlyConstructibleFrom<T, U>) {
    return noexcept(implicitlyConvert<T>(instance<U&&>()));
  } else {
    return noexcept(instance<U&&>().operator T());
  }
}

template <typename T, typename U>
constexpr inline T projectToPointer(U&& u) noexcept(isNoThrowProjectionToPointer<T, U>()) {
  // Performs exactly the conversion that ProjectsToPointer<T, U> accepted.
  if constexpr (ImplicitlyConstructibleFrom<T, U>) {
    return kj::fwd<U>(u);
  } else {
    return kj::fwd<U>(u).operator T();
  }
}

template <typename T, typename U>
concept PointerSafeConstructibleFrom = ConstructibleFrom<T, U> &&
    (!isPointerType<T>() || ProjectsToPointer<RemoveConst<T>, U>);
// Concept: like ConstructibleFrom, except that a pointer type T must satisfy ProjectsToPointer.

template <typename T, typename U>
constexpr inline decltype(auto) pointerSafeSource(U&& u) {
  // The argument from which to direct-initialize a T that satisfies
  // PointerSafeConstructibleFrom<T, U>: u itself, or the pointer that u projects to.
  if constexpr (isPointerType<T>()) {
    return projectToPointer<RemoveConst<T>>(kj::fwd<U>(u));
  } else {
    return kj::fwd<U>(u);
  }
}

template <typename T, typename U>
constexpr bool isNoThrowPointerSafeConstructible() {
  // Whether constructing T from pointerSafeSource<T>(U&&) cannot throw.
  if constexpr (isPointerType<T>()) {
    return isNoThrowProjectionToPointer<RemoveConst<T>, U>() &&
        isNoThrowMoveConstructible<T, RemoveConst<T>>();
  } else {
    return isNoThrowMoveConstructible<T, U>();
  }
}

}  // namespace _ (private)

template <typename T>
concept Cloneable = requires(T& value) { value.clone(); };
// Concept: `T` has a `clone()` member callable on a `T&`.
// Note that this supports mutable cloning because we do not hide interior mutability like
// Rust does.
// `Cloneable<const T>` represent a const-cloneable object which is similar to Rust `Clone`.

template <typename T>
concept Copyable = _::ConstructibleFrom<T, T&>;
// Concept: T has a copy constructor callable on a `T&`.
// Supports mutable copying similar to `Cloneable<T>`.
// Unlike Rust this does not represent trivial to copy object, but simply an object with available
// copy constructor.
// By KJ conventions we avoid heap allocations in copy constructors. Despite of this copying a
// complicated object might still be expensive.

namespace _ {  // private

template <typename T>
auto copyOrClone(T& value) requires Cloneable<T> {
  return value.clone();
}

template <typename T>
Decay<T> copyOrClone(T& value) requires (!Cloneable<T> && Copyable<T>) {
  return Decay<T>(value);
}

}  // namespace _ (private)

template <typename T>
concept NicheOptimizable = _::HasAnyNicheMember<T>;
// Concept for types that support niche optimization in Maybe<T>.
// Matches when ANY niche member is defined, so the niche-optimized specialization is selected.
// The specialization then static_asserts that ALL members are defined, giving a clear error
// message if someone defines only some members.

namespace _ {  // private

template <typename T>
class NullableValue {
  // Class whose interface behaves much like T*, but actually contains an instance of T and a
  // boolean flag indicating nullness.

public:
  inline NullableValue(NullableValue&& other)
      : isSet(other.isSet) {
    if (isSet) {
      ctor(value, kj::mv(other.value));
      try {
        other.destroy();
      } catch (...) {
        // Our dtor won't run if we throw from our ctor, so clean up manually.
        try { dtor(value); } catch (...) {}
        throw;
      }
    }
  }
  inline NullableValue(const NullableValue& other)
      : isSet(other.isSet) {
    if (isSet) {
      ctor(value, other.value);
    }
  }
  inline NullableValue(NullableValue& other)
      : isSet(other.isSet) {
    if (isSet) {
      ctor(value, other.value);
    }
  }
  inline ~NullableValue()
#if _MSC_VER && !defined(__clang__)
      // TODO(msvc): MSVC has a hard time with noexcept specifier expressions that are more complex
      //   than `true` or `false`. We had a workaround for VS2015, but VS2017 regressed.
      noexcept(false)
#else
      noexcept(noexcept(instance<T&>().~T()))
#endif
  {
    if constexpr (noexcept(instance<T&>().~T())) {
      if (isSet) { dtor(value); }
    } else {
      destroy();
    }
  }

  inline T& operator*() & { return value; }
  inline const T& operator*() const & { return value; }
  inline T&& operator*() && { return kj::mv(value); }
  inline const T&& operator*() const && { return kj::mv(value); }
  inline T* operator->() { return &value; }
  inline const T* operator->() const { return &value; }
  inline operator T*() { return isSet ? &value : nullptr; }
  inline operator const T*() const { return isSet ? &value : nullptr; }

  template <typename... Params>
  inline T& emplace(Params&&... params) {
    destroy();
    ctor(value, kj::fwd<Params>(params)...);
    isSet = true;
    return value;
  }

  template <typename... Params>
  inline T& emplaceInit(Params&&... params) {
    ctor(value, kj::fwd<Params>(params)...);
    isSet = true;
    return value;
  }

  inline NullableValue(): isSet(false) {}
  inline NullableValue(T&& t)
      : isSet(true) {
    ctor(value, kj::mv(t));
  }
  inline NullableValue(T& t)
      : isSet(true) {
    ctor(value, t);
  }
  inline NullableValue(const T& t)
      : isSet(true) {
    ctor(value, t);
  }
  template <typename U>
    requires _::ConstructibleFrom<T, U>
  inline NullableValue(U&& other): isSet(true) {
    ctor(value, kj::fwd<U>(other));
  }
  inline NullableValue(decltype(nullptr)): isSet(false) {}

  // NullableValue intentionally has no assignment from NullableValue. The implicitly-declared
  // copy/move-assignment operators are suppressed by our user-declared move constructor and
  // destructor. Maybe handles Maybe-from-Maybe assignment via KJ_IF_SOME + operator=(U&&) below.

  template <typename U = T>
    requires _::AssignableFrom<T, U>
  inline NullableValue& operator=(U&& other) {
    if (isSet) {
      value = kj::fwd<U>(other);
    } else {
      ctor(value, kj::fwd<U>(other));
      isSet = true;
    }
    return *this;
  }
  template <typename U = T>
    requires (!_::AssignableFrom<T, U> && _::ConstructibleFrom<T, U>)
  inline NullableValue& operator=(U&& other) {
    // T has no assignment from U; fall back to destroy + construct.
    // Extract into a temporary first, in case `other` is inside *this's value.
    //
    // TODO(perf): When Maybe uses KJ_IF_SOME for Maybe-from-Maybe assignment, the value passes
    // through an extra move (KJ_IF_SOME's NullableValue temp → sourceTemp here → emplace). This
    // could be eliminated by implementing operator=(NullableValue&&) overloads directly in
    // NullableValue, at the cost of 5 additional overloads per specialization (10 total). The
    // extra move only affects non-move-assignable types.
    T sourceTemp(kj::fwd<U>(other));
    emplace(kj::mv(sourceTemp));
    return *this;
  }

  inline NullableValue& operator=(decltype(nullptr)) {
    destroy();
    return *this;
  }

  inline bool operator==(decltype(nullptr)) const {
    // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.UndefReturn) really confused by coros
    return !isSet;
  }

  NullableValue(const T* t) = delete;
  NullableValue& operator=(const T* other) = delete;
  // We used to permit assigning a Maybe<T> directly from a T*, and the assignment would check for
  // nullness. This turned out never to be useful, and sometimes to be dangerous.

private:
  KJ_ALWAYS_INLINE(void destroy()) {
    if (isSet) {
      isSet = false;
      dtor(value);
    }
  };

  bool isSet = false;

#if _MSC_VER && !defined(__clang__)
#pragma warning(push)
#pragma warning(disable: 4624)
// Warns that the anonymous union has a deleted destructor when T is non-trivial. This warning
// seems broken.
#endif

  union {
    T value;
  };

#if _MSC_VER && !defined(__clang__)
#pragma warning(pop)
#endif

  friend class kj::Maybe<T>;
  template <typename U>
  friend NullableValue<U>&& readMaybe(Maybe<U>&& maybe);
};

template <typename T>
  requires NicheOptimizable<T>
class NullableValue<T> {
  // Partial specialization of NullableValue for niche-optimizable types.
  // Instead of storing a separate bool flag, this uses the type's "none" state.

  // Verify that if any niche member is defined, all are defined.
  static_assert(!HasAnyNicheMember<T> || HasAllNicheMembers<T>,
      "MaybeTraits<T> must define initNone, isNone, and noneIsMoveSafe");

  // Convenience aliases
  static inline void initNone(T* ptr) { MaybeTraits<T>::initNone(ptr); }
  static inline bool isNone(const T& v) { return MaybeTraits<T>::isNone(v); }

public:
  inline NullableValue() { initNone(&value); }
  inline NullableValue(T&& t): value(kj::mv(t)) {}
  inline NullableValue(T& t): value(t) {}
  inline NullableValue(const T& t): value(t) {}

  inline NullableValue(NullableValue&& other) requires(NoneIsMoveSafe<T>)
      : value(kj::mv(other.value)) {
    if (!isNone(other.value)) {
      try {
        other.destroy();
      } catch (...) {
        // Our dtor won't run if we throw from our ctor, so clean up manually.
        try { dtor(value); } catch (...) {}
        throw;
      }
    }
  }
  inline NullableValue(NullableValue&& other) requires(!NoneIsMoveSafe<T>) {
    // Careful not to construct from none values.
    if (other != nullptr) {
      ctor(value, kj::mv(other.value));
      try {
        other.destroy();
      } catch (...) {
        // Our dtor won't run if we throw from our ctor, so clean up manually.
        try { dtor(value); } catch (...) {}
        throw;
      }
    } else {
      initNone(&value);
    }
  }
  inline NullableValue(const NullableValue& other) {
    // Careful not to construct from none values.
    if (other != nullptr) {
      ctor(value, other.value);
    } else {
      initNone(&value);
    }
  }
  inline NullableValue(NullableValue& other) {
    // Careful not to construct from none values.
    if (other != nullptr) {
      ctor(value, other.value);
    } else {
      initNone(&value);
    }
  }
  inline ~NullableValue()
#if _MSC_VER && !defined(__clang__)
      noexcept(false)
#else
      noexcept(noexcept(instance<T&>().~T()))
#endif
  {
    if constexpr (noexcept(instance<T&>().~T())) {
      if (!isNone(value)) { dtor(value); }
    } else {
      destroy();
    }
  }

  inline T& operator*() & { return value; }
  inline const T& operator*() const & { return value; }
  inline T&& operator*() && { return kj::mv(value); }
  inline const T&& operator*() const && { return kj::mv(value); }
  inline T* operator->() { return &value; }
  inline const T* operator->() const { return &value; }
  inline operator T*() { return isNone(value) ? nullptr : &value; }
  inline operator const T*() const { return isNone(value) ? nullptr : &value; }

  template <typename... Params>
  inline T& emplace(Params&&... params) {
    // Exception safety: if dtor or ctor throws, leave in none state.
    // Note: We inline the dtor call here rather than using destroy(), because destroy() would
    // write the none sentinel between dtor and ctor, which is observable for types whose initNone
    // calls the constructor. We want exactly two events here: dtor(old) then ctor(new).
    try {
      if (!isNone(value)) dtor(value);
      ctor(value, kj::fwd<Params>(params)...);
    } catch (...) {
      initNone(&value);  // noexcept - leave in none state
      throw;
    }
    return value;
  }

  template <typename... Params>
  inline T& emplaceInit(Params&&... params) {
    ctor(value, kj::fwd<Params>(params)...);
    return value;
  }

  template <typename U>
    requires _::ConstructibleFrom<T, U>
  inline NullableValue(U&& other): value(kj::fwd<U>(other)) {}
  // Converting constructor for upcasting, e.g. Own<Derived> to NullableValue<Own<Base>>.

  inline NullableValue(decltype(nullptr)) { initNone(&value); }

  // NullableValue intentionally has no assignment from NullableValue. The implicitly-declared
  // copy/move-assignment operators are suppressed by our user-declared move constructor and
  // destructor. Maybe handles Maybe-from-Maybe assignment via KJ_IF_SOME + operator=(U&&) below.

  template <typename U = T>
    requires _::AssignableFrom<T, U>
  inline NullableValue& operator=(U&& other) {
    if (!isNone(value)) {
      value = kj::fwd<U>(other);
    } else {
      ctor(value, kj::fwd<U>(other));
    }
    return *this;
  }
  template <typename U = T>
    requires (!_::AssignableFrom<T, U> && _::ConstructibleFrom<T, U>)
  inline NullableValue& operator=(U&& other) {
    // T has no assignment from U; fall back to destroy + construct.
    // Extract into a temporary first, in case `other` is inside *this's value.
    // See TODO(perf) in the non-niche specialization's fallback overload.
    T sourceTemp(kj::fwd<U>(other));
    emplace(kj::mv(sourceTemp));
    return *this;
  }

  inline NullableValue& operator=(decltype(nullptr)) {
    destroy();
    return *this;
  }

  inline bool operator==(decltype(nullptr)) const { return isNone(value); }

  NullableValue(const T* t) = delete;
  NullableValue& operator=(const T* other) = delete;

private:
  // Destroy the value if set, leaving in none state. Exception-safe: if dtor throws, value is in
  // none state.
  KJ_ALWAYS_INLINE(void destroy()) {
    if (!isNone(value)) {
      try {
        dtor(value);
      } catch (...) {
        initNone(&value);  // noexcept
        throw;
      }
      initNone(&value);
    }
  };

#if _MSC_VER && !defined(__clang__)
#pragma warning(push)
#pragma warning(disable: 4624)
#endif

  // Unlike the default NullableValue template, our `value` is always guaranteed to be initialized
  // for the lifetime of NullableValue (at least outside our own function bodies). However, we must
  // store it in an anonymous union nevertheless. Why is that? The reason is that T might not expose
  // a public constructor for its special none state, so we cannot call a constructor to initialize
  // it. It also may not be a complete type when this NullableValue template is instantiated, so our
  // constructor cannot call a T-returning function to initialize it -- a defined ~T() would be
  // required, even if NRVO would kick in for such a "named constructor" function. That leaves a
  // placement new helper function as our only way to construct it, which means it must remain
  // uninitialized until our "none" constructor body has a chance to start running. So, we need to
  // use an anonymous union.
  union {
    T value;
  };

#if _MSC_VER && !defined(__clang__)
#pragma warning(pop)
#endif

  friend class kj::Maybe<T>;
  template <typename U>
  friend NullableValue<U>&& readMaybe(Maybe<U>&& maybe);
};

template <typename T>
inline NullableValue<T>&& readMaybe(Maybe<T>&& maybe) { return kj::mv(maybe.ptr); }
template <typename T>
inline T* readMaybe(Maybe<T>& maybe) { return maybe.ptr; }
template <typename T>
inline const T* readMaybe(const Maybe<T>& maybe) { return maybe.ptr; }
template <typename T>
inline constexpr T* readMaybe(Maybe<T&>&& maybe) { return maybe.ptr; }
template <typename T>
inline constexpr T* readMaybe(const Maybe<T&>& maybe) { return maybe.ptr; }

template <typename T>
inline constexpr T* readMaybe(T* ptr) { return ptr; }
// Allow KJ_IF_SOME to work on regular pointers.

#ifndef KJ_DEPRECATE_KJ_IF_MAYBE
#define KJ_DEPRECATE_KJ_IF_MAYBE 1
#endif

#if KJ_DEPRECATE_KJ_IF_MAYBE
[[deprecated("KJ_IF_MAYBE is deprecated and will be removed. Please use KJ_IF_SOME instead.")]]
constexpr int KJ_IF_MAYBE_IS_DEPRECATED = 0;
#define KJ_DEPRECATE_KJ_IF_MAYBE_STMT \
    [[maybe_unused]] int KJ_UNIQUE_NAME(deprecation) = ::kj::_::KJ_IF_MAYBE_IS_DEPRECATED
#else
#define KJ_DEPRECATE_KJ_IF_MAYBE_STMT
#endif
// Before KJ_IF_SOME, we used KJ_IF_MAYBE, which does exactly the same thing as KJ_IF_SOME, but
// provides a guaranteed-non-null pointer to the wrapped object instead of a reference. This has a
// tendency to allow authors to inadvertently use pointers where they mean to use references. For
// example, in `KJ_IF_MAYBE(obj, maybe) { KJ_LOG(INFO, obj); }` would stringify and log the address
// of the object living in `maybe`, rather than the object itself as perhaps intended.
//
// Due to this footgun, we've deprecated KJ_IF_MAYBE in favor of KJ_IF_SOME. Please use KJ_IF_SOME.

#ifndef KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR
#define KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR 1
#endif

#if KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR
#define KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR \
    [[deprecated("Using nullptr as an empty Maybe is deprecated and will be removed. " \
      "Please use kj::none for this purpose instead.")]]
#else
#define KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
#endif
// Originally, we used `nullptr` to mean "an empty Maybe" in comparisons and initializations. For
// example, `maybe == nullptr` would be true if `maybe` contained no value, and `Maybe<T>(nullptr)`
// could be used to explicitly initialize an empty Maybe. This isn't the best design, because
// `nullptr` could itself be a valid constructor parameter for the wrapped type T.
//
// Due to this flaw, we've deprecated using `nullptr` to mean "an empty Maybe" in favor of
// `kj::none`. Please use `kj::none`.

#if __GNUC__ || __clang__
// Both clang and GCC understand the GCC set of pragma directives.
#define KJ_SILENCE_DANGLING_ELSE_BEGIN \
    _Pragma("GCC diagnostic push") \
    _Pragma("GCC diagnostic ignored \"-Wdangling-else\"")
#define KJ_SILENCE_DANGLING_ELSE_END \
    _Pragma("GCC diagnostic pop")
#else  // __GNUC__ || __clang__
// I guess we'll find out if MSVC needs similar warning suppression.
#define KJ_SILENCE_DANGLING_ELSE_BEGIN
#define KJ_SILENCE_DANGLING_ELSE_END
#endif  // __GNUC__

}  // namespace _ (private)

#define KJ_IF_MAYBE(name, exp) \
    if (KJ_DEPRECATE_KJ_IF_MAYBE_STMT; auto name = ::kj::_::readMaybe(exp))

// The outer `if` intentionally has an unbraced body (the inner `if`) so that the caller can
// supply the braced block and an optional `else`.
// NOLINTBEGIN(readability-inconsistent-ifelse-braces)
#define KJ_IF_SOME(name, exp) \
    KJ_SILENCE_DANGLING_ELSE_BEGIN \
    if (auto KJ_UNIQUE_NAME(_##name) = ::kj::_::readMaybe(exp)) \
      if (auto& name = *KJ_UNIQUE_NAME(_##name); false) {} else \
    KJ_SILENCE_DANGLING_ELSE_END
// NOLINTEND(readability-inconsistent-ifelse-braces)

struct None {};
static constexpr None none;
// A "none" value solely for use in comparisons with and initializations of Maybes. `kj::none` will
// compare equal to all empty Maybes, and will compare not-equal to all non-empty Maybes. If you
// construct or assign to a Maybe from `kj::none`, the constructed/assigned Maybe will be empty.

template <typename T>
inline Maybe<T> some(T&& t) { return Maybe<T>(kj::mv(t)); }
// Helper function to auto-deduce maybe argument.
// Useful when there is a complicated conversion chain to T to avoid spelling types out.

#if __GNUC__ || __clang__
// These two macros provide a friendly syntax to extract the value of a Maybe or return early.
//
// Use KJ_UNWRAP_OR_RETURN if you just want to return a simple value when the Maybe is null:
//
//     int foo(Maybe<int> maybe) {
//       int value = KJ_UNWRAP_OR_RETURN(maybe, -1);
//       // ... use value ...
//     }
//
// For functions returning void, omit the second parameter to KJ_UNWRAP_OR_RETURN:
//
//     void foo(Maybe<int> maybe) {
//       int value = KJ_UNWRAP_OR_RETURN(maybe);
//       // ... use value ...
//     }
//
// Use KJ_UNWRAP_OR if you want to execute a block with multiple statements.
//
//     int foo(Maybe<int> maybe) {
//       int value = KJ_UNWRAP_OR(maybe, {
//         KJ_LOG(ERROR, "problem!!!");
//         return -1;
//       });
//       // ... use value ...
//     }
//
// The block MUST return at the end or you will get a compiler error
//
// Unfortunately, these macros seem impossible to express without using GCC's non-standard
// "statement expressions" extension. IIFEs don't do the trick here because a lambda cannot
// return out of the parent scope. These macros should therefore only be used in projects that
// target GCC or GCC-compatible compilers.
//
// `__GNUC__` is not defined when using LLVM's MSVC-compatible compiler driver `clang-cl` (even
// though clang supports the required extension), hence the additional `|| __clang__`.

#define KJ_UNWRAP_OR_RETURN(value, ...) \
  (*({ \
    auto _kj_result = ::kj::_::readMaybe(value); \
    if (!_kj_result) { \
      return __VA_ARGS__; \
    } \
    kj::mv(_kj_result); \
  }))

#define KJ_UNWRAP_OR(value, block) \
  (*({ \
    auto _kj_result = ::kj::_::readMaybe(value); \
    if (!_kj_result) { \
      block; \
      asm("KJ_UNWRAP_OR_block_is_missing_return_statement\n"); \
    } \
    kj::mv(_kj_result); \
  }))
#endif

template <typename T>
class Maybe {
  // A T, or nullptr.
  //
  // Maybe<U> converts to Maybe<T> when U can construct T; the conversion is implicit iff U → T is.
  // This applies to all types, not only pointer types. A pointer type T (see PointerTraits) must
  // be produced implicitly or by an explicit conversion operator of U, since other constructions
  // may build it from a temporary; see ProjectsToPointer. Lvalue sources convert
  // from U& (or const U& for const sources); moving converts from U&& and clears the source.
  // Constructing from a moved Maybe<U&> copies from the referent instead of moving it, then clears
  // the reference. Assignment from a moved Maybe<U&> also clears the reference; see the assignment
  // operator notes below.
  // Empty sources produce empty results without invoking the conversion.
  //
  // These conversions do not extend the lifetime of borrowed data. For example, converting a
  // Maybe<String> to Maybe<StringPtr> borrows from the original String; do not move the owner
  // into such a conversion, since it would be destroyed and leave the pointer dangling.

public:
  Maybe(): ptr(nullptr) {}
  Maybe(T&& t) noexcept(isNoThrowMoveConstructible<T>()): ptr(kj::mv(t)) {}
  Maybe(T& t): ptr(t) {}
  Maybe(const T& t): ptr(t) {}
  Maybe(Maybe&& other) noexcept(isNoThrowMoveConstructible<T>()): ptr(kj::mv(other.ptr)) {}
  Maybe(const Maybe& other): ptr(other.ptr) {}
  Maybe(Maybe& other): ptr(other.ptr) {}

  template <typename U>
    requires _::PointerSafeConstructibleFrom<T, U>
  explicit(!_::ImplicitlyConstructibleFrom<T, U>)
  Maybe(Maybe<U>&& other) noexcept(_::isNoThrowPointerSafeConstructible<T, U>()) {
    KJ_IF_SOME(val, kj::mv(other)) {
      ptr.emplaceInit(_::pointerSafeSource<T>(kj::mv(val)));
    }
  }
  template <typename U>
    requires _::PointerSafeConstructibleFrom<T, U&>
  explicit(!_::ImplicitlyConstructibleFrom<T, U&>)
  Maybe(Maybe<U&>&& other) {
    KJ_IF_SOME(val, other) {
      ptr.emplaceInit(_::pointerSafeSource<T>(val));
      other = kj::none;
    }
  }
  template <typename U>
    requires _::PointerSafeConstructibleFrom<T, U&>
  explicit(!_::ImplicitlyConstructibleFrom<T, U&>)
  Maybe(Maybe<U>& other) {
    KJ_IF_SOME(val, other) {
      ptr.emplaceInit(_::pointerSafeSource<T>(val));
    }
  }
  template <typename U>
    requires _::PointerSafeConstructibleFrom<T, const U&>
  explicit(!_::ImplicitlyConstructibleFrom<T, const U&>)
  Maybe(const Maybe<U>& other) {
    KJ_IF_SOME(val, other) {
      ptr.emplaceInit(_::pointerSafeSource<T>(val));
    }
  }

  template <typename U>
    requires _::HasConvertingConstructorFlag<T> &&  // Only when MaybeTraits<T> opts in
             _::PointerSafeConstructibleFrom<T, U>
  explicit(!_::ImplicitlyConstructibleFrom<T, U>)  // Follow the underlying conversion's explicitness
  Maybe(U&& value) noexcept(_::isNoThrowPointerSafeConstructible<T, U>())
      : ptr(_::pointerSafeSource<T>(kj::fwd<U>(value))) {}
  // Converting constructor: allows constructing Maybe<T> from a U that is convertible to T.
  // Only exists when MaybeTraits<T>::convertingConstructor is true.
  // Implicit when U is implicitly convertible to T, explicit otherwise.
  //
  // Note: When enabled, this converting constructor is preferred over the Maybe<T> copy constructor
  // for Maybe<T>-derived types, because taking U&& directly is a better match than derived-to-base
  // slicing. Why would would this matter? If a Maybe-like class is implemented using
  // inheritance-by-implementation, and has a sloppy variadic constructor template which
  // perfectly forwards to Maybe, then that constructor will end up choosing to forward to this
  // converting constructor, rather than to the Maybe copy constructor. When compiling the expression
  // MaybeDerived<T>(MaybeDerived<T>(...)), the compiler ends up trying to construct T with the
  // Maybe<T>-derived argument, which is either a compiler error or, if T actually has a compatible
  // constructor, highly surprising. This comment also applies to the converting assignment
  // operator, defined elsewhere. The correct solution is to avoid implementation-by-inheritance,
  // or at least use `using Maybe<T>::Maybe` for such Maybe-derived types.

  KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
  Maybe(decltype(nullptr)): ptr(nullptr) {}

  Maybe(kj::None): ptr(nullptr) {}

  template <typename... Params>
  inline T& emplace(Params&&... params) {
    // Replace this Maybe's content with a new value constructed by passing the given parameters to
    // T's constructor. This can be used to initialize a Maybe without copying or even moving a T.
    // Returns a reference to the newly-constructed value.
    return ptr.emplace(kj::fwd<Params>(params)...);
  }

  template <typename... Params>
  inline T& emplaceInit(Params&&... params) {
    // A variant of `emplace` which assume `this` to be empty.
    // Generates more efficient code by not invoking `~T`.
    KJ_IREQUIRE(ptr == nullptr, "emplaceInit() requires an empty Maybe");
    return ptr.emplaceInit(kj::fwd<Params>(params)...);
  }

  inline Maybe& emplaceInit(Maybe&& other) {
    // A variant of `Maybe& operator=(T&& other)` which assume `this` to be empty.
    // Generates more efficient code by not invoking `~T`.
    KJ_IREQUIRE(ptr == nullptr, "emplaceInit() requires an empty Maybe");
    KJ_IF_SOME(val, kj::mv(other)) {
      ptr.emplaceInit(kj::mv(val));
    }
    return *this;
  }

  // Assignment operators.
  //
  // When both `*this` and the source are valueful, the assignment delegates to T's own
  // move-assignment operator when T has one. This means that T's operator= is responsible for
  // safely handling the transition, including the case where the source is inside `*this`'s value
  // (e.g., `head = kj::mv(head->next)` in a linked list of `Maybe<Own<T>>`), and the case where
  // T's destructor reentrantly accesses this Maybe (e.g., cascading destructions in an intrusive
  // linked list). Reentrant assignment — where the old value's destructor observes this Maybe — is
  // only safe when T defines its own assignment operator that correctly handles it, i.e. one that
  // makes the new value observable before destroying the old value. For example, Own<T>'s
  // move-assignment saves the old pointer, takes the new pointer, then disposes the old pointer, so
  // reentrant observers always see the new value.
  //
  // When T lacks the corresponding assignment operator, the fallback is to move-construct a
  // temporary from the source (extracting it before destroying *this), then emplace from the
  // temporary. This is safe when `other` is inside *this's value, but NOT safe for reentrancy:
  // the old value's destructor runs while the Maybe is cleared.
  //
  // When the source is valueful but `*this` is empty, the new value is emplaced (constructed).
  // When the source is empty but `*this` is valueful, the old value is destroyed.
  //
  // operator=(T&&/T&/const T&) delegates directly to NullableValue::operator=(U&&).
  //
  // operator=(Maybe&&/const Maybe&/Maybe<U>&&/Maybe<U>&/const Maybe<U>&) uses KJ_IF_SOME to extract
  // the source value, then delegates to NullableValue::operator=(U&&). For the move variants,
  // KJ_IF_SOME goes through NullableValue's move constructor, which clears the source to a
  // well-defined empty state. Assigning from a moved Maybe<U&> moves from the referent when T is
  // implicitly constructible from it (otherwise it copies from the referent), and clears the source
  // reference before assigning, so the source is cleared even if it lives inside *this's value.
  //
  // Converting assignments from Maybe<U> require U → T to be implicit, matching the implicit
  // converting constructors. For explicit conversions, construct first: `m = Maybe<T>(other)`.
  //
  // emplace() and operator=(kj::none) are NOT safe against reentrant access from T's destructor.
  // If T's destructor may reentrantly access the enclosing Maybe, use a pattern that goes through
  // T's assignment operator instead (e.g., assign a new value, or use T's own nulling operation).

  inline Maybe& operator=(T&& other) {
    ptr = kj::mv(other);
    return *this;
  }
  inline Maybe& operator=(T& other) {
    ptr = other;
    return *this;
  }
  inline Maybe& operator=(const T& other) {
    ptr = other;
    return *this;
  }

  inline Maybe& operator=(Maybe&& other) {
    KJ_IF_SOME(val, kj::mv(other)) {
      ptr = kj::mv(val);
    } else {
      ptr = nullptr;
    }
    return *this;
  }
  inline Maybe& operator=(Maybe& other) {
    return *this = static_cast<const Maybe&>(other);
  }
  inline Maybe& operator=(const Maybe& other) {
    KJ_IF_SOME(val, other) {
      ptr = val;
    } else {
      ptr = nullptr;
    }
    return *this;
  }

  template <typename U>
    requires (!isReference<U>()) && _::ImplicitlyConstructibleFrom<T, U&&>
  Maybe& operator=(Maybe<U>&& other) {
    KJ_IF_SOME(val, kj::mv(other)) {
      ptr = kj::mv(val);
    } else {
      ptr = nullptr;
    }
    return *this;
  }
  template <typename U>
    requires _::ImplicitlyConstructibleFrom<T, U&&> || _::ImplicitlyConstructibleFrom<T, U&>
  Maybe& operator=(Maybe<U&>&& other) {
    // A moved Maybe<U&> moves from the referent, preserving its constness, or copies from it if
    // T can't be constructed from an rvalue. Either way, the source reference is cleared.
    KJ_IF_SOME(val, other) {
      // Clear the source first: it may live inside *this's value, which assignment may destroy.
      // `val` refers to the referent, not to `other`, so it remains valid.
      other = kj::none;
      if constexpr (_::ImplicitlyConstructibleFrom<T, U&&>) {
        ptr = kj::mv(val);
      } else {
        ptr = val;
      }
    } else {
      ptr = nullptr;
    }
    return *this;
  }
  template <typename U>
    requires _::ImplicitlyConstructibleFrom<T, U&>
  Maybe& operator=(Maybe<U>& other) {
    KJ_IF_SOME(val, other) {
      ptr = val;
    } else {
      ptr = nullptr;
    }
    return *this;
  }
  template <typename U>
    requires _::ImplicitlyConstructibleFrom<T, const U&>
  Maybe& operator=(const Maybe<U>& other) {
    KJ_IF_SOME(val, other) {
      ptr = val;
    } else {
      ptr = nullptr;
    }
    return *this;
  }

  template <typename U>
    requires _::HasConvertingConstructorFlag<T> &&  // Only when MaybeTraits<T> opts in
             _::ImplicitlyConstructibleFrom<T, U>
  Maybe& operator=(U&& value) {
    // Delegate to NullableValue::operator=(U&&).
    ptr = kj::fwd<U>(value);
    return *this;
  }
  // Converting assignment: allows assigning a U that is implicitly convertible to T.
  // Only exists when MaybeTraits<T>::convertingConstructor is true.
  // Like the converting constructor, this follows the underlying conversion's explicitness;
  // for explicit conversions, construct first: `m = T(value)`.
  //
  // Note: This converting assignment operator may be preferred over the copy assignment operator
  // for Maybe<T>-derived types. See the longer note on the converting constructor for a deeper
  // explanation.

  KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
  inline Maybe& operator=(decltype(nullptr)) {
    ptr = nullptr;
    return *this;
  }

  KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
  inline bool operator==(decltype(nullptr)) const { return ptr == nullptr; }

  inline Maybe& operator=(kj::None) {
    ptr = nullptr;
    return *this;
  }
  inline bool operator==(kj::None) const { return ptr == nullptr; }

  inline bool operator==(const Maybe<T>& other) const {
    if (ptr == nullptr) {
      return other == kj::none;
    } else {
      return other.ptr != nullptr && *ptr == *other.ptr;
    }
  }

  Maybe(const T* t) = delete;
  Maybe& operator=(const T* other) = delete;
  // We used to permit assigning a Maybe<T> directly from a T*, and the assignment would check for
  // nullness. This turned out never to be useful, and sometimes to be dangerous.

  template <typename U>
    requires _::DerefConvertsTo<T, U>
  operator Maybe<U&>() & {
    // Implicit conversion to Maybe<U&> when MaybeTraits<T>::dereferencingConversion is true
    // and *T returns something convertible to U&. This allows Maybe<Own<X>> to convert to Maybe<X&>.
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return **ptr;
    }
  }

  template <typename U>
    requires _::DerefConvertsTo<T, U>
  operator Maybe<U&>() && {
    // Rvalue version. This is safe when the temporary Maybe<Own<X>> lives for the duration of the
    // function call that receives the Maybe<X&>.
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return **ptr;
    }
  }

  template <typename U>
    requires _::DerefConvertsTo<T, const U>
  operator Maybe<const U&>() const & {
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return **ptr;
    }
  }

  template <typename U>
    requires _::DerefConvertsTo<T, const U>
  operator Maybe<const U&>() const && {
    // Rvalue version.
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return **ptr;
    }
  }

  T& assertSome() & {
    // Returns the contained value. The Maybe must not be none.
    KJ_IREQUIRE(ptr != nullptr, "null Maybe<> dereference");
    return *ptr;
  }
  const T& assertSome() const & {
    // Returns the contained value. The Maybe must not be none.
    KJ_IREQUIRE(ptr != nullptr, "null Maybe<> dereference");
    return *ptr;
  }
  T assertSome() && {
    // Returns and removes the contained value. The Maybe must not be none.
    KJ_IREQUIRE(ptr != nullptr, "null Maybe<> dereference");
    T result(kj::mv(*ptr));
    ptr = nullptr;
    return result;
  }
  const T&& assertSome() const && {
    // Returns the contained value. The Maybe must not be none.
    KJ_IREQUIRE(ptr != nullptr, "null Maybe<> dereference");
    return kj::mv(*ptr);
  }

  void assertNone() const {
    // Verifies that the Maybe does not contain a value.
    KJ_IREQUIRE(ptr == nullptr, "expected Maybe<> to be none");
  }

  T& orDefault(T& defaultValue) & {
    if (ptr == nullptr) {
      return defaultValue;
    } else {
      return *ptr;
    }
  }
  const T& orDefault(const T& defaultValue) const & {
    if (ptr == nullptr) {
      return defaultValue;
    } else {
      return *ptr;
    }
  }
  T&& orDefault(T&& defaultValue) && {
    if (ptr == nullptr) {
      return kj::mv(defaultValue);
    } else {
      return kj::mv(*ptr);
    }
  }
  const T&& orDefault(const T&& defaultValue) const && {
    if (ptr == nullptr) {
      return kj::mv(defaultValue);
    } else {
      return kj::mv(*ptr);
    }
  }

  template <typename F,
      typename Result = decltype(instance<bool>() ? instance<T&>() : instance<F>()())>
  Result orDefault(F&& lazyDefaultValue) & {
    if (ptr == nullptr) {
      return lazyDefaultValue();
    } else {
      return *ptr;
    }
  }

  template <typename F,
      typename Result = decltype(instance<bool>() ? instance<const T&>() : instance<F>()())>
  Result orDefault(F&& lazyDefaultValue) const & {
    if (ptr == nullptr) {
      return lazyDefaultValue();
    } else {
      return *ptr;
    }
  }

  template <typename F,
      typename Result = decltype(instance<bool>() ? instance<T&&>() : instance<F>()())>
  Result orDefault(F&& lazyDefaultValue) && {
    if (ptr == nullptr) {
      return lazyDefaultValue();
    } else {
      return kj::mv(*ptr);
    }
  }

  template <typename F,
      typename Result = decltype(instance<bool>() ? instance<const T&&>() : instance<F>()())>
  Result orDefault(F&& lazyDefaultValue) const && {
    if (ptr == nullptr) {
      return lazyDefaultValue();
    } else {
      return kj::mv(*ptr);
    }
  }

  auto clone() requires Cloneable<T> {
    // Clones the value if it is not none.
    // Returns Maybe<decltype(t.clone())>
    using U = decltype(instance<T&>().clone());
    if (ptr == nullptr) {
      return Maybe<U>(kj::none);
    } else {
      return Maybe<U>(ptr->clone());
    }
  }

  auto clone() const requires Cloneable<const T> {
    // Clones the value if it is not none.
    // Returns Maybe<decltype(t.clone())>
    using U = decltype(instance<const T&>().clone());
    if (ptr == nullptr) {
      return Maybe<U>(kj::none);
    } else {
      return Maybe<U>(ptr->clone());
    }
  }

  template <typename Func>
  auto map(Func&& f) & -> Maybe<decltype(f(instance<T&>()))> {
    // See KJ_MAP for a more ergonomic interface.
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return f(*ptr);
    }
  }

  template <typename Func>
  auto map(Func&& f) const & -> Maybe<decltype(f(instance<const T&>()))> {
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return f(*ptr);
    }
  }

  template <typename Func>
  auto map(Func&& f) && -> Maybe<decltype(f(instance<T&&>()))> {
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return f(kj::mv(*ptr));
    }
  }

  template <typename Func>
  auto map(Func&& f) const && -> Maybe<decltype(f(instance<const T&&>()))> {
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return f(kj::mv(*ptr));
    }
  }

private:
  _::NullableValue<T> ptr;

  template <typename U>
  friend class Maybe;
  template <typename U>
  friend _::NullableValue<U>&& _::readMaybe(Maybe<U>&& maybe);
  template <typename U>
  friend U* _::readMaybe(Maybe<U>& maybe);
  template <typename U>
  friend const U* _::readMaybe(const Maybe<U>& maybe);
};

template <typename T>
class Maybe<T&> {
public:
  constexpr Maybe(): ptr(nullptr) {}
  constexpr Maybe(T& t): ptr(&t) {}
  constexpr Maybe(T* t): ptr(t) {}

  inline constexpr Maybe(PropagateConst<T, Maybe>& other): ptr(other.ptr) {}
  // Allow const copy only if `T` itself is const. Otherwise allow only non-const copy, to
  // protect transitive constness. Clang is happy for this constructor to be declared `= default`
  // since, after evaluation of `PropagateConst`, it does end up being a default-able constructor.
  // But, GCC and MSVC both complain about that, claiming this constructor cannot be declared
  // default. I don't know who is correct, but whatever, we'll write out an implementation, fine.
  //
  // Note that we can't solve this by inheriting DisallowConstCopyIfNotConst<T> because we want
  // to override the move constructor, and if we override the move constructor then we must define
  // the copy constructor here.

  inline constexpr Maybe(Maybe&& other) noexcept: ptr(other.ptr) { other.ptr = nullptr; }

  template <typename U>
  inline constexpr Maybe(Maybe<U&>& other): ptr(other.ptr) {}
  template <typename U>
  inline constexpr Maybe(const Maybe<U&>& other): ptr(const_cast<const U*>(other.ptr)) {}
  template <typename U>
  inline constexpr Maybe(Maybe<U&>&& other) noexcept: ptr(other.ptr) { other.ptr = nullptr; }
  template <typename U>
  inline constexpr Maybe(const Maybe<U&>&& other) = delete;
  template <typename U, typename = EnableIf<canConvert<U*, T*>()>>
  constexpr Maybe(Maybe<U>& other): ptr(other.ptr.operator U*()) {}
  template <typename U, typename = EnableIf<canConvert<const U*, T*>()>>
  constexpr Maybe(const Maybe<U>& other): ptr(other.ptr.operator const U*()) {}

  KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
  inline constexpr Maybe(decltype(nullptr)): ptr(nullptr) {}

  inline constexpr Maybe(kj::None): ptr(nullptr) {}

  KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
  inline constexpr Maybe& operator=(decltype(nullptr)) { ptr = nullptr; return *this; }

  inline constexpr Maybe& operator=(T& other) { ptr = &other; return *this; }
  inline constexpr Maybe& operator=(T* other) { ptr = other; return *this; }
  inline constexpr Maybe& operator=(PropagateConst<T, Maybe>& other) {
    ptr = other.ptr;
    return *this;
  }
  inline constexpr Maybe& operator=(Maybe&& other) {
    ptr = other.ptr;
    other.ptr = nullptr;
    return *this;
  }
  template <typename U>
  inline constexpr Maybe& operator=(Maybe<U&>& other) { ptr = other.ptr; return *this; }
  template <typename U>
  inline constexpr Maybe& operator=(const Maybe<const U&>& other) {
    ptr = other.ptr;
    return *this;
  }
  template <typename U>
  inline constexpr Maybe& operator=(Maybe<U&>&& other) {
    ptr = other.ptr;
    other.ptr = nullptr;
    return *this;
  }
  template <typename U>
  inline Maybe& operator=(const Maybe<U&>&& other) = delete;
  Maybe& operator=(RemoveConst<T>&& other) = delete;
  template <typename U>
    requires (!isReference<U>())
  Maybe& operator=(Maybe<U>&& other) = delete;
  // Assigning from a temporary would leave this Maybe<T&> dangling.

  KJ_DEPRECATE_EMPTY_MAYBE_FROM_NULLPTR_ATTR
  inline constexpr bool operator==(decltype(nullptr)) const { return ptr == nullptr; }

  inline constexpr Maybe& operator=(kj::None) { ptr = nullptr; return *this; }
  inline constexpr bool operator==(kj::None) const { return ptr == nullptr; }

  constexpr T& assertSome() & {
    // Returns the referenced value. The Maybe must not be none.
    KJ_IREQUIRE(ptr != nullptr, "null Maybe<> dereference");
    return *ptr;
  }
  constexpr const T& assertSome() const & {
    // Returns the referenced value. The Maybe must not be none.
    KJ_IREQUIRE(ptr != nullptr, "null Maybe<> dereference");
    return *ptr;
  }
  constexpr T& assertSome() && {
    // Returns the referenced value. The Maybe must not be none.
    KJ_IREQUIRE(ptr != nullptr, "null Maybe<> dereference");
    return *ptr;
  }
  constexpr const T& assertSome() const && {
    // Returns the referenced value. The Maybe must not be none.
    KJ_IREQUIRE(ptr != nullptr, "null Maybe<> dereference");
    return *ptr;
  }

  constexpr void assertNone() const {
    // Verifies that the Maybe does not contain a reference.
    KJ_IREQUIRE(ptr == nullptr, "expected Maybe<> to be none");
  }

  constexpr T& orDefault(T& defaultValue) {
    if (ptr == nullptr) {
      return defaultValue;
    } else {
      return *ptr;
    }
  }
  constexpr const T& orDefault(const T& defaultValue) const {
    if (ptr == nullptr) {
      return defaultValue;
    } else {
      return *ptr;
    }
  }

  auto clone() requires Cloneable<T> {
    // Clones the value (not a reference) if reference is not none.
    using U = decltype(instance<T&>().clone());
    if (ptr == nullptr) {
      return Maybe<U>(kj::none);
    } else {
      return Maybe<U>(ptr->clone());
    }
  }

  auto clone() const requires Cloneable<const T> {
    // Clones the value (not a reference) if reference is not none.
    using U = decltype(instance<const T&>().clone());
    if (ptr == nullptr) {
      return Maybe<U>(kj::none);
    } else {
      const T& ref = *ptr;
      return Maybe<U>(ref.clone());
    }
  }

  template <typename Func>
  constexpr auto map(Func&& f) -> Maybe<decltype(f(instance<T&>()))> {
    // See KJ_MAP for a more ergonomic interface.
    if (ptr == nullptr) {
      return kj::none;
    } else {
      return f(*ptr);
    }
  }

  template <typename Func>
  constexpr auto map(Func&& f) const -> Maybe<decltype(f(instance<const T&>()))> {
    if (ptr == nullptr) {
      return kj::none;
    } else {
      const T& ref = *ptr;
      return f(ref);
    }
  }

private:
  T* ptr;

  template <typename U>
  friend class Maybe;
  template <typename U>
  friend constexpr U* _::readMaybe(Maybe<U&>&& maybe);
  template <typename U>
  friend constexpr U* _::readMaybe(const Maybe<U&>& maybe);
};

// =======================================================================================
// KJ_MAP

#define KJ_MAP(elementName, array) \
  ::kj::_::Mapper<KJ_DECLTYPE_REF(array)>(array) * \
  [&](typename ::kj::_::Mapper<KJ_DECLTYPE_REF(array)>::Element elementName)
// Applies a function to each element of a container or Maybe, returning the mapped result.
// For arrays/containers (include kj/array.h), returns Array<Result>.
// For Maybe<T>, returns Maybe<Result>.
//
//     StringPtr foo = "abcd";
//     Array<char> bar = KJ_MAP(c, foo) -> char { return c + 1; };
//
//     Maybe<int> m = 42;
//     Maybe<int> doubled = KJ_MAP(x, m) -> int { return x * 2; };
//
// The trailing return type (e.g. `-> int`) is not required — the lambda's return type can be
// deduced — but it is good practice for readability and to catch type errors early.
//
// For Maybe in particular, KJ_MAP automatically deduces the correct lambda parameter type, which
// avoids confusing "no matching function" errors that arise when calling Maybe::map() directly
// with a mismatched parameter type (e.g. taking a move-only type by value, or using a completely
// wrong type). These errors are confusing because SFINAE in map()'s return type silently removes
// the overload from consideration rather than pointing at the real problem.

namespace _ {  // private

template <typename T>
struct Mapper;
// Primary template, intentionally undefined.
// Partial specializations below handle Maybe<T>.
// A constrained specialization in kj/array.h handles iterable containers.

template <typename T>
struct Mapper<Maybe<T>&> {
  Maybe<T>& maybe;
  Mapper(Maybe<T>& m): maybe(m) {}
  template <typename Func>
  auto operator*(Func&& func) { return maybe.map(kj::fwd<Func>(func)); }
  typedef T& Element;
};

template <typename T>
struct Mapper<const Maybe<T>&> {
  const Maybe<T>& maybe;
  Mapper(const Maybe<T>& m): maybe(m) {}
  template <typename Func>
  auto operator*(Func&& func) { return maybe.map(kj::fwd<Func>(func)); }
  typedef const T& Element;
};

template <typename T>
struct Mapper<const Maybe<T&>&> {
  // Explicit specialization for const Maybe holding a reference. Without this,
  // Mapper<const Maybe<T>&> would match with T=U&, and then `const T&` (our Element typedef)
  // would undergo substitution as `const (U&) &`. In C++, const applied to a reference type is
  // ignored (you can't const-qualify a reference itself), so `const (U&)` collapses to `U&`,
  // and then reference collapsing gives `U& &` -> `U&`. The result is Element = U& instead of
  // const U&, silently losing constness. By matching T& explicitly here, T deduces to the
  // non-reference type U, and `const T&` is straightforwardly `const U&`.
  const Maybe<T&>& maybe;
  Mapper(const Maybe<T&>& m): maybe(m) {}
  template <typename Func>
  auto operator*(Func&& func) { return maybe.map(kj::fwd<Func>(func)); }
  typedef const T& Element;
};

template <typename T>
struct Mapper<Maybe<T>> {
  Maybe<T> maybe;
  Mapper(Maybe<T>&& m): maybe(kj::mv(m)) {}
  template <typename Func>
  auto operator*(Func&& func) { return kj::mv(maybe).map(kj::fwd<Func>(func)); }
  typedef T&& Element;
};

}  // namespace _ (private)

// =======================================================================================
// ArrayPtr
//
// So common that we put it in common.h rather than array.h.

}  // namespace kj

#if KJ_ASSERT_ARRAYPTR_COUNTERS
#include "atomic.h"
#endif

namespace kj {

template <typename T>
class Array;
template <typename T>
class ArrayPtr;

class String;
class StringPtr;
class ConstString;

template <typename T> struct PointerTraits<ArrayPtr<T>>: PointerTypeTraits<isConst<T>()> {};
template <> struct PointerTraits<StringPtr>: PointerTypeTraits</*readOnly=*/true> {};

namespace _ {  // private
class SplitIteratorEnd;

template <typename T>
class SplitIterator;

template <typename T>
class SplitIterable;
}  // namespace _ (private)

namespace _ {  // private

class ArrayPtrCounterTracker {
  // Registers one live ArrayPtr with an optional AtomicPtrCounter. Copying an ArrayPtr creates
  // another live ArrayPtr and increments the counter, while moving transfers the registration and
  // clears the source. When counters are disabled this class is empty, and [[no_unique_address]]
  // makes it take no space in ArrayPtr.
public:
  ArrayPtrCounterTracker() = default;
#if KJ_ASSERT_ARRAYPTR_COUNTERS
  inline constexpr ArrayPtrCounterTracker(const Maybe<AtomicPtrCounter&>& source)
      : counter(const_cast<Maybe<AtomicPtrCounter&>&>(source)) { inc(); }
  inline constexpr ArrayPtrCounterTracker(const ArrayPtrCounterTracker& other)
      : counter(const_cast<Maybe<AtomicPtrCounter&>&>(other.counter)) { inc(); }
  inline constexpr ArrayPtrCounterTracker(ArrayPtrCounterTracker&& other)
      : counter(other.counter) { other.counter = kj::none; }
  inline constexpr ~ArrayPtrCounterTracker() { dec(); }

  inline constexpr ArrayPtrCounterTracker& operator=(const ArrayPtrCounterTracker& other) {
    setCounter(other.counter);
    return *this;
  }
  inline constexpr ArrayPtrCounterTracker& operator=(ArrayPtrCounterTracker&& other) {
    if (this != &other) {
      dec();
      counter = other.counter;
      other.counter = kj::none;
    }
    return *this;
  }

  inline constexpr void clear() { setCounter(kj::none); }

private:
  Maybe<AtomicPtrCounter&> counter;

  inline constexpr void setCounter(const Maybe<AtomicPtrCounter&>& newCounter) {
    dec();
    counter = const_cast<Maybe<AtomicPtrCounter&>&>(newCounter);
    inc();
  }

  inline constexpr void inc() { KJ_IF_SOME(c, counter) { c.inc(); } }
  inline constexpr void dec() { KJ_IF_SOME(c, counter) { c.dec(); } }
#else
  inline constexpr void clear() {}
#endif
};

}  // namespace _ (private)

template <typename T>
class ArrayPtr: public DisallowConstCopyIfNotConst<T> {
  // A pointer to an array.  Includes a size.  Like any pointer, it doesn't own the target data,
  // and passing by value only copies the pointer, not the target.

public:
  inline constexpr ArrayPtr(): ptr(nullptr), size_(0) {}
  inline constexpr ArrayPtr(decltype(nullptr)): ptr(nullptr), size_(0) {}
  inline constexpr ArrayPtr(T* ptr KJ_LIFETIMEBOUND, size_t size): ptr(ptr), size_(size) {}
  inline constexpr ArrayPtr(T* begin KJ_LIFETIMEBOUND, T* end KJ_LIFETIMEBOUND)
      : ptr(begin), size_(end - begin) {}
  inline constexpr ArrayPtr(PropagateConst<T, ArrayPtr>& other) noexcept
      : ptr(other.ptr), size_(other.size_), counterTracker(other.counterTracker) {}
  inline constexpr ArrayPtr(ArrayPtr&& other) noexcept
      : ptr(other.ptr), size_(other.size_), counterTracker(kj::mv(other.counterTracker)) {
    other.ptr = nullptr;
    other.size_ = 0;
  }
  inline constexpr ArrayPtr& operator=(PropagateConst<T, ArrayPtr>& other) {
    counterTracker = other.counterTracker;
    ptr = other.ptr;
    size_ = other.size_;
    return *this;
  }
  inline constexpr ArrayPtr& operator=(ArrayPtr&& other) {
    if (this != &other) {
      counterTracker = kj::mv(other.counterTracker);
      ptr = other.ptr;
      size_ = other.size_;
      other.ptr = nullptr;
      other.size_ = 0;
    }
    return *this;
  }
  ArrayPtr<T>& operator=(Array<T>&&) = delete;
  ArrayPtr<T>& operator=(decltype(nullptr)) {
    counterTracker.clear();
    ptr = nullptr;
    size_ = 0;
    return *this;
  }

#if __GNUC__ && !__clang__ && __GNUC__ >= 9
// GCC 9 added a warning when we take an initializer_list as a constructor parameter and save a
// pointer to its content in a class member. GCC apparently imagines we're going to do something
// dumb like this:
//     ArrayPtr<const int> ptr = { 1, 2, 3 };
//     foo(ptr[1]); // undefined behavior!
// Any KJ programmer should be able to recognize that this is UB, because an ArrayPtr does not own
// its content. That's not what this constructor is for, though. This constructor is meant to allow
// code like this:
//     int foo(ArrayPtr<const int> p);
//     // ... later ...
//     foo({1, 2, 3});
// In this case, the initializer_list's backing array, like any temporary, lives until the end of
// the statement `foo({1, 2, 3});`. Therefore, it lives at least until the call to foo() has
// returned, which is exactly what we care about. This usage is fine! GCC is wrong to warn.
//
// Amusingly, Clang's implementation has a similar type that they call ArrayRef which apparently
// triggers this same GCC warning. My guess is that Clang will not introduce a similar warning
// given that it triggers on their own, legitimate code.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winit-list-lifetime"
#endif
  inline KJ_CONSTEXPR() ArrayPtr(
      ::std::initializer_list<RemoveConstOrDisable<T>> init KJ_LIFETIMEBOUND)
      : ptr(init.begin()), size_(init.size()) {}
#if __GNUC__ && !__clang__ && __GNUC__ >= 9
#pragma GCC diagnostic pop
#endif

  template <size_t size>
  inline constexpr ArrayPtr(KJ_LIFETIMEBOUND T (&native)[size]): ptr(native), size_(size) {
    // Construct an ArrayPtr from a native C-style array.
    //
    // We disable this constructor for const char arrays because otherwise you would be able to
    // implicitly convert a character literal to ArrayPtr<const char>, which sounds really great,
    // except that the NUL terminator would be included, which probably isn't what you intended.
    //
    // TODO(someday): Maybe we should support character literals but explicitly chop off the NUL
    //   terminator. This could do the wrong thing if someone tries to construct an
    //   ArrayPtr<const char> from a non-NUL-terminated char array, but evidence suggests that all
    //   real use cases are in fact intending to remove the NUL terminator. It's convenient to be
    //   able to specify ArrayPtr<const char> as a parameter type and be able to accept strings
    //   as input in addition to arrays. Currently, you'll need overloading to support string
    //   literals in this case, but if you overload StringPtr, then you'll find that several
    //   conversions (e.g. from String and from a literal char array) become ambiguous! You end up
    //   having to overload for literal char arrays specifically which is cumbersome.

    static_assert(!isSameType<T, const char>(),
        "Can't implicitly convert literal char array to ArrayPtr because we don't know if "
        "you meant to include the NUL terminator. We may change this in the future to "
        "automatically drop the NUL terminator. For now, try explicitly converting to StringPtr, "
        "which can in turn implicitly convert to ArrayPtr<const char>.");
    static_assert(!isSameType<T, const char16_t>(), "see above");
    static_assert(!isSameType<T, const char32_t>(), "see above");
  }

  inline operator ArrayPtr<const T>() const & noexcept {
    return ArrayPtr<const T>(ptr, size_, counterTracker);
  }
  inline operator ArrayPtr<const T>() && noexcept {
    ArrayPtr source;
    kj::swp(source, *this);
    return ArrayPtr<const T>(source.ptr, source.size_, source.counterTracker);
  }
  inline operator ArrayPtr<const T>() const && noexcept {
    return ArrayPtr<const T>(ptr, size_, counterTracker);
  }
  inline ArrayPtr<const T> asConst() const & {
    return operator ArrayPtr<const T>();
  }
  inline ArrayPtr<const T> asConst() && {
    return kj::mv(*this);
  }
  inline ArrayPtr<const T> asConst() const && {
    return operator ArrayPtr<const T>();
  }

  inline constexpr size_t size() const { return size_; }
  inline constexpr const T& operator[](size_t index) const {
    KJ_IREQUIRE(index < size_, "Out-of-bounds ArrayPtr access.", index, size_);
    return ptr[index];
  }
  inline T& operator[](size_t index) {
    KJ_IREQUIRE(index < size_, "Out-of-bounds ArrayPtr access.", index, size_);
    return ptr[index];
  }

  inline constexpr T* begin() { return ptr; }
  inline constexpr T* end() { return ptr + size_; }
  inline constexpr T& front() { return *ptr; }
  inline constexpr T& back() { return *(ptr + size_ - 1); }
  inline constexpr const T* begin() const { return ptr; }
  inline constexpr const T* end() const { return ptr + size_; }
  inline constexpr const T& front() const { return *ptr; }
  inline constexpr const T& back() const { return *(ptr + size_ - 1); }

  inline constexpr ArrayPtr<const T> slice(size_t start, size_t end) const {
    KJ_IREQUIRE(start <= end && end <= size_, "Out-of-bounds ArrayPtr::slice().",
        start, end, size_);
    return ArrayPtr<const T>(ptr + start, end - start, counterTracker);
  }
  inline constexpr ArrayPtr slice(size_t start, size_t end) {
    KJ_IREQUIRE(start <= end && end <= size_, "Out-of-bounds ArrayPtr::slice().",
        start, end, size_);
    return ArrayPtr(ptr + start, end - start, counterTracker);
  }
  inline constexpr ArrayPtr<const T> slice(size_t start) const {
    KJ_IREQUIRE(start <= size_, "Out-of-bounds ArrayPtr::slice().", start, size_);
    return ArrayPtr<const T>(ptr + start, size_ - start, counterTracker);
  }
  inline constexpr ArrayPtr slice(size_t start) {
    KJ_IREQUIRE(start <= size_, "Out-of-bounds ArrayPtr::slice().", start, size_);
    return ArrayPtr(ptr + start, size_ - start, counterTracker);
  }
  inline constexpr bool startsWith(const ArrayPtr<const T>& other) const {
    return other.size() <= size_ && first(other.size()) == other;
  }
  inline constexpr bool endsWith(const ArrayPtr<const T>& other) const {
    return other.size() <= size_ && slice(size_ - other.size(), size_) == other;
  }

  // NOLINTBEGIN(*-arrayptr-slice-zero)
  inline constexpr ArrayPtr first(size_t count) { return slice(0, count); }
  inline constexpr ArrayPtr<const T> first(size_t count) const { return slice(0, count); }
  // NOLINTEND(*-arrayptr-slice-zero)

  inline Maybe<size_t> findFirst(const T& match) const {
    for (size_t i = 0; i < size_; i++) {
      if (ptr[i] == match) {
        return i;
      }
    }
    return kj::none;
  }
  inline Maybe<size_t> findLast(const T& match) const {
    for (size_t i = size_; i--;) {
      if (ptr[i] == match) {
        return i;
      }
    }
    return kj::none;
  }

  inline auto split(T delim) { return _::SplitIterable<T>(*this, kj::mv(delim)); }
  inline auto split(T delim) const { return _::SplitIterable<const T>(asConst(), kj::mv(delim)); }
  // Returns iterator of segments (ArrayPtr<T>)

  constexpr ArrayPtr<PropagateConst<T, byte>> asBytes() const & {
    // Reinterpret the array as a byte array. This is explicitly legal under C++ aliasing
    // rules.
    KJ_ASSERT_CAN_MEMCPY(RemoveConst<T>);
    return ArrayPtr<PropagateConst<T, byte>>(
        reinterpret_cast<PropagateConst<T, byte>*>(ptr), size_ * sizeof(T), counterTracker);
  }
  inline ArrayPtr<PropagateConst<T, byte>> asBytes() && {
    KJ_ASSERT_CAN_MEMCPY(RemoveConst<T>);
    ArrayPtr source;
    kj::swp(source, *this);
    return ArrayPtr<PropagateConst<T, byte>>(
        reinterpret_cast<PropagateConst<T, byte>*>(source.ptr),
        source.size_ * sizeof(T), source.counterTracker);
  }
  constexpr ArrayPtr<PropagateConst<T, byte>> asBytes() const && {
    KJ_ASSERT_CAN_MEMCPY(RemoveConst<T>);
    return ArrayPtr<PropagateConst<T, byte>>(
        reinterpret_cast<PropagateConst<T, byte>*>(ptr), size_ * sizeof(T), counterTracker);
  }
  inline ArrayPtr<PropagateConst<T, char>> asChars() const & {
    // Reinterpret the array as a char array. This is explicitly legal under C++ aliasing
    // rules.
    KJ_ASSERT_CAN_MEMCPY(RemoveConst<T>);
    return ArrayPtr<PropagateConst<T, char>>(
        reinterpret_cast<PropagateConst<T, char>*>(ptr), size_ * sizeof(T), counterTracker);
  }
  inline ArrayPtr<PropagateConst<T, char>> asChars() && {
    KJ_ASSERT_CAN_MEMCPY(RemoveConst<T>);
    ArrayPtr source;
    kj::swp(source, *this);
    return ArrayPtr<PropagateConst<T, char>>(
        reinterpret_cast<PropagateConst<T, char>*>(source.ptr),
        source.size_ * sizeof(T), source.counterTracker);
  }
  inline ArrayPtr<PropagateConst<T, char>> asChars() const && {
    KJ_ASSERT_CAN_MEMCPY(RemoveConst<T>);
    return ArrayPtr<PropagateConst<T, char>>(
        reinterpret_cast<PropagateConst<T, char>*>(ptr), size_ * sizeof(T), counterTracker);
  }

  inline constexpr bool operator==(decltype(nullptr)) const { return size_ == 0; }

  inline constexpr bool operator==(const ArrayPtr& other) const {
    if (size_ != other.size_) return false;
#if KJ_HAS_COMPILER_FEATURE(cxx_constexpr_string_builtins)
    if (isIntegral<RemoveConst<T>>()) {
      if (size_ == 0) return true;
      return __builtin_memcmp(ptr, other.ptr, size_ * sizeof(T)) == 0;
    }
#endif
    for (size_t i = 0; i < size_; i++) {
      if (ptr[i] != other[i]) return false;
    }
    return true;
  }

  template <typename U>
  inline constexpr bool operator==(const ArrayPtr<U>& other) const {
    if (size_ != other.size()) return false;
    for (size_t i = 0; i < size_; i++) {
      if (ptr[i] != other[i]) return false;
    }
    return true;
  }

  inline constexpr bool operator<(const ArrayPtr& other) const {
    size_t comparisonSize = kj::min(size_, other.size_);
    if constexpr (isSameType<RemoveConst<T>, char>() || isSameType<RemoveConst<T>, unsigned char>()) {
#if KJ_HAS_COMPILER_FEATURE(cxx_constexpr_string_builtins)
      int ret = __builtin_memcmp(ptr, other.ptr, comparisonSize * sizeof(T));
      if (ret != 0) {
        return ret < 0;
      }
#else
      for (size_t i = 0; i < comparisonSize; ++i) {
        if (static_cast<unsigned char>(ptr[i]) != static_cast<unsigned char>(other.ptr[i])) {
          return static_cast<unsigned char>(ptr[i]) < static_cast<unsigned char>(other.ptr[i]);
        }
      }
#endif
    } else {
      for (size_t i = 0; i < comparisonSize; i++) {
        bool ret = ptr[i] == other.ptr[i];
        if (!ret) {
          return ptr[i] < other.ptr[i];
        }
      }
    }
    // arrays are equal up to comparisonSize
    return size_ < other.size_;
  }

  inline constexpr bool operator<=(const ArrayPtr& other) const { return !(other < *this); }
  inline constexpr bool operator>=(const ArrayPtr& other) const { return other <= *this; }
  // Note that only strongly ordered types are currently supported
  inline constexpr bool operator> (const ArrayPtr& other) const { return other < *this; }

  template <typename... Attachments>
  Array<T> attach(Attachments&&... attachments) const KJ_WARN_UNUSED_RESULT;
  // Like Array<T>::attach(), but also promotes an ArrayPtr to an Array. Generally the attachment
  // should be an object that actually owns the array that the ArrayPtr is pointing at.
  //
  // You must include kj/array.h to call this.

  template <typename U>
  inline auto as() & { return asImpl((U*)nullptr, *this); }
  // Syntax sugar for invoking asImpl(U*, ArrayPtr&).
  // Used to chain conversion calls rather than wrap with function.

  template <typename U>
  inline auto as() const & { return asImpl((U*)nullptr, *this); }
  // Syntax sugar for invoking asImpl(U*, const ArrayPtr&).
  // Used to chain conversion calls rather than wrap with function.

  template <typename U>
  inline auto as() && { return asImpl((U*)nullptr, kj::mv(*this)); }

  template <typename U>
  inline auto as() const && { return asImpl((U*)nullptr, kj::mv(*this)); }

  auto clone() & requires (Cloneable<T> || Copyable<T>);
  auto clone() const & requires (Cloneable<const T> || Copyable<const T>);
  auto clone() && requires (Cloneable<T> || Copyable<T>);
  auto clone() const && requires (Cloneable<const T> || Copyable<const T>);
  // Deep-clone or copy into a heap-owned array. The rvalue overload clears this pointer.

  inline void fill(T t) {
    // Fill the area by copying t over every element.

    for (size_t i = 0; i < size_; i++) { ptr[i] = t; }
    // All modern compilers are smart enough to optimize this loop for simple T's.
    // libc++ std::fill doesn't have memset specialization either.
  }

  inline void fill(ArrayPtr<const T> other) {
    // Fill the area by copying each element of other, in sequence, over every element.
    const size_t otherSize = other.size();
    KJ_IREQUIRE(otherSize > 0, "fill requires non-empty source array");
    T* __restrict__ dst = begin();
    const T* __restrict__ src = other.begin();
    size_t counter = 0;
    for (size_t s = size_, i = 0; i < s; i++) {
      dst[i] = src[counter];
      if (++counter == otherSize) counter = 0;
    }
  }

  inline void copyFrom(kj::ArrayPtr<const T> other) {
    // Copy data from the other array pointer.
    // Arrays have to be of the same size and memory area MUST NOT overlap.
    KJ_IREQUIRE(size_ == other.size(), "copy requires arrays of the same size",
        size_, other.size());
    KJ_IREQUIRE(!intersects(other), "copy memory area must not overlap");
    T* __restrict__ dst = begin();
    const T* __restrict__ src = other.begin();
    for (size_t s = size_, i = 0; i < s; i++) { dst[i] = src[i]; }
  }

  inline void write(kj::ArrayPtr<const T> other) {
    // Copy data to the head of this pointer, then advance past the copied data.
    // Out-of-bounds exception is raised if data does not fit.
    // NOLINTNEXTLINE(*-arrayptr-first-copyfrom)
    first(other.size()).copyFrom(other); // first will do a bounds check
    ptr += other.size();
    size_ -= other.size();
  }

  inline void write(kj::ArrayPtr<const kj::ArrayPtr<const T>> pieces) {
    // Copy pieces of data to the head of this pointer, then advancing past the copied data.
    // Pieces are bound-checked individually, i.e. the data can be partially written when raising
    // an out-of-bounds exception.
    for (auto piece: pieces) { write(piece); }
  }

private:
  T* ptr;
  size_t size_;
  KJ_NO_UNIQUE_ADDRESS _::ArrayPtrCounterTracker counterTracker;

  inline constexpr ArrayPtr(
      T* ptr, size_t size, const _::ArrayPtrCounterTracker& sourceCounter)
      : ptr(ptr), size_(size), counterTracker(sourceCounter) {}
#if KJ_ASSERT_ARRAYPTR_COUNTERS
  inline constexpr ArrayPtr(
      T* ptr, size_t size, const Maybe<_::AtomicPtrCounter&>& sourceCounter)
      : ptr(ptr), size_(size), counterTracker(sourceCounter) {}
#endif

  inline bool intersects(kj::ArrayPtr<const T> other) const {
    // Checks if memory area intersects with another pointer.

    // Memory _does not_ intersect if one of the arrays is completely on one side of the other:
    //    begin() >= other.end() || other.begin() >= end()
    // Negating the expression gets the result:
    return begin() < other.end() && other.begin() < end();
  }

  template <typename>
  friend class ArrayPtr;
  template <typename>
  friend class Array;
  friend class String;
  friend class StringPtr;
  friend class ConstString;
};

template <typename T>
class StaticArrayPtr: public ArrayPtr<T> {
  // An ArrayPtr whose backing data has static storage duration. Like ArrayPtr, this does not own
  // the data. Callers constructing one directly must ensure the data lives for the whole program.
  static_assert(isConst<T>(), "StaticArrayPtr must point to const data.");

public:
  inline constexpr StaticArrayPtr(): ArrayPtr<T>() {}
  inline constexpr StaticArrayPtr(decltype(nullptr)): ArrayPtr<T>(nullptr) {}
  inline constexpr StaticArrayPtr(T* ptr, size_t size): ArrayPtr<T>(ptr, size) {}

  inline constexpr StaticArrayPtr slice(size_t start, size_t end) const {
    return StaticArrayPtr(ArrayPtr<T>::slice(start, end));
  }
  inline constexpr StaticArrayPtr slice(size_t start) const {
    return StaticArrayPtr(ArrayPtr<T>::slice(start));
  }
  inline constexpr StaticArrayPtr first(size_t count) const {
    return StaticArrayPtr(ArrayPtr<T>::first(count));
  }

  inline constexpr StaticArrayPtr<const byte> asBytes() const {
    if constexpr (isSameType<T, const byte>()) {
      return *this;
    } else {
      return StaticArrayPtr<const byte>(ArrayPtr<T>::asBytes());
    }
  }

private:
  inline explicit constexpr StaticArrayPtr(ArrayPtr<T> ptr): ArrayPtr<T>(kj::mv(ptr)) {}
  template <typename>
  friend class StaticArrayPtr;
};

namespace _ {  // private

class SplitIteratorEnd {};

template <typename T>
class SplitIterator {
public:
  inline SplitIterator(ArrayPtr<T> array, T delim) : array(array), end(0), delim(kj::mv(delim)) {
    nextSegment();
  }

  inline ArrayPtr<T> operator*() { return array.first(end); }

  inline SplitIterator& operator++() {
    if (end == array.size()) {
      end = array.size() + 1;
    } else {
      array = array.slice(end + 1);
      nextSegment();
    }
    return *this;
  }

  inline bool operator==(const SplitIterator& other) const {
    return array == other.array && end == other.end;
  }
  inline bool operator==(SplitIteratorEnd) const { return end == array.size() + 1; }

private:
  ArrayPtr<T> array;
  // The remaining suffix starting at the current segment.
  size_t end;
  // Delimiter index, array.size() for the final segment, or array.size() + 1 when exhausted.
  
  const T delim;

  inline void nextSegment() {
    KJ_IF_SOME(index, array.findFirst(delim)) {
      end = index;
    } else {
      end = array.size();
    }
  }
};

template <typename T>
class SplitIterable {
public:
  inline SplitIterable(ArrayPtr<T> array, T&& delim) : array(array), delim(kj::mv(delim)) {}
  inline SplitIterator<T> begin() { return SplitIterator<T>(array, delim); }
  inline SplitIterator<const T> begin() const { return SplitIterator<const T>(array.asConst(), delim); }
  inline SplitIteratorEnd end() const { return SplitIteratorEnd(); }

private:
  ArrayPtr<T> array;
  const T delim;
};

}  // namespace _ (private)

template <>
inline Maybe<size_t> ArrayPtr<const char>::findFirst(const char& c) const {
  if (size_ == 0) return kj::none;
  const char* pos = reinterpret_cast<const char*>(memchr(ptr, c, size_));
  if (pos == nullptr) {
    return kj::none;
  } else {
    return pos - ptr;
  }
}

template <>
inline Maybe<size_t> ArrayPtr<char>::findFirst(const char& c) const {
  if (size_ == 0) return kj::none;
  char* pos = reinterpret_cast<char*>(memchr(ptr, c, size_));
  if (pos == nullptr) {
    return kj::none;
  } else {
    return pos - ptr;
  }
}

template <>
inline Maybe<size_t> ArrayPtr<const byte>::findFirst(const byte& c) const {
  if (size_ == 0) return kj::none;
  const byte* pos = reinterpret_cast<const byte*>(memchr(ptr, c, size_));
  if (pos == nullptr) {
    return kj::none;
  } else {
    return pos - ptr;
  }
}

template <>
inline Maybe<size_t> ArrayPtr<byte>::findFirst(const byte& c) const {
  if (size_ == 0) return kj::none;
  byte* pos = reinterpret_cast<byte*>(memchr(ptr, c, size_));
  if (pos == nullptr) {
    return kj::none;
  } else {
    return pos - ptr;
  }
}

// glibc has a memrchr() for reverse search but it's non-standard, so we don't bother optimizing
// findLast(), which isn't used much anyway.

template <typename T>
inline constexpr ArrayPtr<T> arrayPtr(T* ptr KJ_LIFETIMEBOUND, size_t size) {
  // Use this function to construct ArrayPtrs without writing out the type name.
  return ArrayPtr<T>(ptr, size);
}

template <typename T>
inline constexpr ArrayPtr<T> arrayPtr(T* begin KJ_LIFETIMEBOUND, T* end KJ_LIFETIMEBOUND) {
  // Use this function to construct ArrayPtrs without writing out the type name.
  return ArrayPtr<T>(begin, end);
}

template <typename T>
inline constexpr ArrayPtr<T> arrayPtr(T& t KJ_LIFETIMEBOUND) {
  // Construct ArrayPtr pointing to a single object instance.
  return arrayPtr(&t, 1); //NOLINT(*-arrayptr-singleton)
}

template <typename T, size_t s>
inline constexpr ArrayPtr<T> arrayPtr(T (&arr)[s]) {
  // Use this function to construct ArrayPtrs without writing out the type name.
  return ArrayPtr<T>(arr);
}

template <typename... Params>
auto asBytes(Params&&... params) {
  return kj::arrayPtr(kj::fwd<Params>(params)...).asBytes(); // NOLINT(*-arrayptr-as-bytes)
}

// =======================================================================================
// Casts

template <typename To, typename From>
To implicitCast(From&& from) {
  // `implicitCast<T>(value)` casts `value` to type `T` only if the conversion is implicit.  Useful
  // for e.g. resolving ambiguous overloads without sacrificing type-safety.
  return kj::fwd<From>(from);
}

template <typename To, typename From>
Maybe<To&> dynamicDowncastIfAvailable(From& from) {
  // If RTTI is disabled, always returns kj::none.  Otherwise, works like dynamic_cast.  Useful
  // in situations where dynamic_cast could allow an optimization, but isn't strictly necessary
  // for correctness.  It is highly recommended that you try to arrange all your dynamic_casts
  // this way, as a dynamic_cast that is necessary for correctness implies a flaw in the interface
  // design.

  // Force a compile error if To is not a subtype of From.  Cross-casting is rare; if it is needed
  // we should have a separate cast function like dynamicCrosscastIfAvailable().
  if (false) {
    kj::implicitCast<From*>(kj::implicitCast<To*>(nullptr));
  }

#if KJ_NO_RTTI
  return kj::none;
#else
  return dynamic_cast<To*>(&from);
#endif
}

template <typename To, typename From>
To& downcast(From& from) {
  // Down-cast a value to a sub-type, asserting that the cast is valid.  In opt mode this is a
  // static_cast, but in debug mode (when RTTI is enabled) a dynamic_cast will be used to verify
  // that the value really has the requested type.

  // Force a compile error if To is not a subtype of From.
  if (false) {
    kj::implicitCast<From*>(kj::implicitCast<To*>(nullptr));
  }

#if !KJ_NO_RTTI
  KJ_IREQUIRE(dynamic_cast<To*>(&from) != nullptr, "Value cannot be downcast() to requested type.");
#endif

  return static_cast<To&>(from);
}

#if !KJ_NO_RTTI
template <typename To, typename From>
Maybe<To&> tryDowncast(From& from) {
  // Identical to `dynamicDowncastIfAvailable()` except for use in code where RTTI is known to be
  // enabled always. Use this when the calling code cannot cope with a spurious `none` result from
  // RTTI being disabled.

  // Force a compile error if To is not a subtype of From.  Cross-casting is rare; if it is needed
  // we should have a separate cast function like tryCrosscast().
  if (false) {
    kj::implicitCast<From*>(kj::implicitCast<To*>(nullptr));
  }

  return dynamic_cast<To*>(&from);
}
#endif

// =======================================================================================
// Defer

namespace _ {  // private

template <typename Func>
class Deferred {
public:
  Deferred(Func&& func): maybeFunc(kj::fwd<Func>(func)) {}
  ~Deferred() noexcept(false) {
    run();
  }
  KJ_DISALLOW_COPY(Deferred);

  Deferred(Deferred&&) = default;
  // Since we use a kj::Maybe, the default move constructor does exactly what we want it to do.

  void run() {
    // Move `maybeFunc` to the local scope so that even if we throw, we destroy the functor we had.
    auto maybeLocalFunc = kj::mv(maybeFunc);
    KJ_IF_SOME(func, maybeLocalFunc) {
      func();
    }
  }

  void cancel() {
    maybeFunc = kj::none;
  }

private:
  kj::Maybe<Func> maybeFunc;
  // Note that `Func` may actually be an lvalue reference because `kj::defer` takes its argument via
  // universal reference. `kj::Maybe` has specializations for lvalue reference types, so this works
  // out.
};

struct DeferHelper {
  // Helper for KJ_DEFER() { ... }; syntax. The operator* takes a lambda and returns a Deferred.
  template <typename Func>
  Deferred<Func> operator*(Func&& func) {
    return Deferred<Func>(kj::fwd<Func>(func));
  }
};

}  // namespace _ (private)

template <typename Func>
_::Deferred<Func> defer(Func&& func) {
  // Returns an object which will invoke the given functor in its destructor. The object is not
  // copyable but is move-constructable with the semantics you'd expect. Since the return type is
  // private, you need to assign to an `auto` variable.
  //
  // The KJ_DEFER macro provides slightly more convenient syntax for the common case where you
  // want some code to run at current scope exit.
  //
  // KJ_DEFER does not support move-assignment for its returned objects. If you need to reuse the
  // variable for your deferred function object, then you will want to write your own class for that
  // purpose.

  return _::Deferred<Func>(kj::fwd<Func>(func));
}

// Selects between:
//   KJ_DEFER(code);      -> legacy syntax, code inside macro argument
//   KJ_DEFER() { code }; -> block syntax, code outside macro argument
#define KJ_DEFER_LEGACY_(code) auto KJ_UNIQUE_NAME(_kjDefer) = ::kj::defer([&](){code;})
#define KJ_DEFER_BLOCK_ auto KJ_UNIQUE_NAME(_kjDefer) = ::kj::_::DeferHelper{} * [&]()
#define KJ_DEFER_SELECT_(_0, _1, selected, ...) selected
#define KJ_DEFER(...) KJ_DEFER_SELECT_(_placeholder __VA_OPT__(,) __VA_ARGS__, \
    KJ_DEFER_LEGACY_(__VA_ARGS__), KJ_DEFER_BLOCK_)
// Run the given code when the function exits, whether by return or exception.
//
// Two syntaxes are supported:
//
//     KJ_DEFER(doSomething());              // Traditional syntax (code as macro argument)
//     KJ_DEFER() { doSomething(); };        // Block syntax (code outside macro argument)
//
// The block syntax is preferred when the deferred code itself uses statement macros like
// KJ_IF_SOME, because those macros use _Pragma directives that don't work correctly when
// nested inside another macro's arguments.

// =======================================================================================
// IsDisallowedInCoroutine

namespace _ {

template <typename T, typename = void>
struct IsDisallowedInCoroutine {
  static constexpr bool value = false;
};

template <typename T>
struct IsDisallowedInCoroutine<T, typename Decay<T>::_kj_DissalowedInCoroutine> {
  static constexpr bool value = true;
};

template <typename T>
struct IsDisallowedInCoroutine<T*, typename T::_kj_DissalowedInCoroutine> {
  static constexpr bool value = true;
};

template <typename T>
constexpr bool isDisallowedInCoroutine() {
  return IsDisallowedInCoroutine<T>::value;
}

}  // namespace _

#define KJ_DISALLOW_AS_COROUTINE_PARAM \
  using _kj_DissalowedInCoroutine = void; \
  template<typename T> friend constexpr bool kj::_::isDisallowedInCoroutine(); \
  template<typename T, typename> friend struct kj::_::IsDisallowedInCoroutine
// Place in the body of a class or struct to indicate that an instance of or reference to this
// type cannot be passed as the parameter to a KJ coroutine. This makes sense, for example, for
// mutex locks, or other types which should never be held across a co_await.
//
// (Types annotated with this likely also should not be used as local variables inside coroutines,
// but there is no way for us to enforce that.)
//
// struct Foo {
//    KJ_DISALLOW_AS_COROUTINE_PARAM;
// }
//

template<typename T, typename = EnableIf<KJ_HAS_TRIVIAL_CONSTRUCTOR(T)>>
inline void memzero(T& t) {
  // Zero-initialize memory region belonging to t. Type-safe wrapper around `memset`.
  memset(&t, 0, sizeof(T));  // NOLINT(*-ban-memset)
}

namespace _ {
template <size_t N>
struct ByteLiteral {
  // Helper class to implement _kjb suffix: constexpr is not allowed to cast `char*`
  // to `unsigned char*`. To overcome this limitation every char needs to be cast individually
  // (which is apparently ok for constexpr).
  // This class may not contain any private members, or else you get a
  // misleading compiler error.

  constexpr ByteLiteral(const char (&init)[N]) {
    for (auto i = 0; i < N-1; ++i) data[i] = (kj::byte)(init[i]);
  }
  constexpr size_t size() const { return N - 1; }
  constexpr const kj::byte* begin() const { return data; }
  kj::byte data[N-1]; // do not store 0-terminator
};

template<>
struct ByteLiteral<1ul> {
  // Empty string specialization to avoid `data` array of 0 size.
  constexpr ByteLiteral(const char (&init)[1]) { }
  constexpr size_t size() const { return 0; }
  constexpr const kj::byte* begin() const { return nullptr; }
};

}

class ThreadId {
  // Unique thread identifier.
  // Implemented as thread_local address, so could be efficient even for production
  // environments especially with LTO.

public:
  static ThreadId current();
  // Obtain current thread id

  inline bool operator==(const ThreadId& other) const = default;

  void assertCurrentThread() const;
  // KJ_ASSERTs that current thread matches this identifier.

private:
  inline ThreadId(void* id) : id(id) {}
  void* id;
};

template <typename U, typename T>
decltype(auto) from(T&& t) {
  // Helper method for uniform conversion of non-kj objects to kj.
  // Usage: `kj::from<Something>(t)` that will translate into fromImpl((Something*)nullptr, t) call.
  return fromImpl((U*)nullptr, kj::fwd<T>(t));
}

}  // namespace kj

template <kj::_::ByteLiteral s>
constexpr kj::StaticArrayPtr<const kj::byte> operator ""_kjb() {
  // "string"_kjb creates constexpr byte array pointer to the content of the string
  // WITHOUT the trailing 0.
  return kj::StaticArrayPtr<const kj::byte>(s.begin(), s.size());
};

KJ_END_HEADER
