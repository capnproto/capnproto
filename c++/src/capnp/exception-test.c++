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

#include "exception.h"
#include "message.h"
#include <kj/test.h>

namespace capnp {
namespace {

KJ_TEST("standalone exception and its clone own all decoded data") {
  auto copy = []() {
    kj::Exception original(kj::Exception::Type::OVERLOADED, "source.cc", 42, kj::str("busy"));
    original.wrapContext("inner.cc", 1, kj::str("reading"));
    original.wrapContext("outer.cc", 2, kj::str("opening"));
    original.setRemoteTrace(kj::str("remote frames"));
    original.setDetail(123, kj::heapArray<kj::byte>({0, 255, 1}));
    original.setDetail(Exception::REMOTE_DETAIL_ID, kj::heapArray<kj::byte>(0));
    MallocMessageBuilder message;
    auto builder = message.initRoot<Exception>();
    kj::serializeException(original, builder);
    return kj::deserializeException(builder.asReader()).clone();
  }();

  KJ_EXPECT(copy.getType() == kj::Exception::Type::OVERLOADED);
  KJ_EXPECT(copy.getDescription() == "busy");
  KJ_EXPECT(kj::StringPtr(copy.getFile()) == "source.cc");
  KJ_EXPECT(copy.getLine() == 42);
  KJ_EXPECT(copy.getRemoteTrace() == "remote frames");
  const kj::byte expected[] = {0, 255, 1};
  KJ_EXPECT(KJ_ASSERT_NONNULL(copy.getDetail(123)) == kj::arrayPtr(expected));
  KJ_EXPECT(KJ_ASSERT_NONNULL(copy.getDetail(Exception::REMOTE_DETAIL_ID)).size() == 0);
  auto& outer = KJ_ASSERT_NONNULL(copy.getContext());
  KJ_EXPECT(kj::StringPtr(outer.file) == "outer.cc");
  KJ_EXPECT(outer.line == 2 && outer.description == "opening");
  auto& inner = *KJ_ASSERT_NONNULL(outer.next);
  KJ_EXPECT(kj::StringPtr(inner.file) == "inner.cc");
  KJ_EXPECT(inner.line == 1 && inner.description == "reading");
  KJ_EXPECT(inner.next == kj::none);
}

KJ_TEST("standalone serialization does not mark a local exception as remote") {
  MallocMessageBuilder message;
  auto builder = message.initRoot<Exception>();
  kj::serializeException(KJ_EXCEPTION(FAILED, "remote exception: local text"), builder);
  auto copy = kj::deserializeException(builder);
  KJ_EXPECT(copy.getDetail(Exception::REMOTE_DETAIL_ID) == kj::none);
}

KJ_TEST("deep context is truncated without replacing the original exception") {
  auto original = KJ_EXCEPTION(FAILED, "original failure");
  for (int i = 256; i >= 0; --i) {
    original.wrapContext("caller.cc", i, kj::str("calling"));
  }
  MallocMessageBuilder message;
  auto builder = message.initRoot<Exception>();
  kj::serializeException(original, builder);
  KJ_EXPECT(builder.getReason() == "original failure");
  auto encoded = builder.getContext();
  KJ_ASSERT(encoded.size() == 256);
  KJ_EXPECT(encoded[0].getLine() == 0 && encoded[255].getLine() == 255);

  // A peer may send more frames than the local encoder would emit.
  auto incoming = builder.initContext(257);
  for (auto i: kj::indices(incoming)) incoming[i].setLine(i);
  auto copy = kj::deserializeException(builder);
  KJ_EXPECT(copy.getDescription() == "original failure");
  auto context = copy.getContext();
  for (int i = 0; i < 256; ++i) {
    auto& frame = KJ_ASSERT_NONNULL(context);
    KJ_EXPECT(frame.line == i);
    context = frame.next;
  }
  KJ_EXPECT(context == kj::none);
}

KJ_TEST("unknown exception types and absent detail data are tolerated") {
  MallocMessageBuilder message;
  auto builder = message.initRoot<Exception>();
  builder.setType(static_cast<Exception::Type>(0xffff));
  builder.initDetails(1)[0].setDetailId(123);
  auto copy = kj::deserializeException(builder);
  KJ_EXPECT(copy.getType() == kj::Exception::Type::FAILED);
  KJ_EXPECT(copy.getDetails().size() == 0);
}

}  // namespace
}  // namespace capnp
